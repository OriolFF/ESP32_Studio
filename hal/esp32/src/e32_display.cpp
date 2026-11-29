// e32_display.cpp - TFT_eSPI panel output (double-buffered DMA bands) and XPT2046 touch.
//
// The DMA strip technique (render into one buffer while the other is being sent; dmaWait before
// moving the address window) follows
// retro_bt/src/nes.cpp and retro_bt/src/gb/gameboy.cpp (the retro console firmware). The touch
// read and its calibration follow retro_bt/src/ui.cpp touchRead; values come from the profile.
#include <Arduino.h>
#include <TFT_eSPI.h>
#include <esp_heap_caps.h>

#include "e32_internal.h"
#include "e32_render.h"

namespace {

TFT_eSPI tft;
uint16_t *bands[2] = {nullptr, nullptr};
// Draw list arena and per-band hashes for the shared renderer (hal/common/e32_render.c).
alignas(8) uint8_t arena[E32_DRAW_LIST_BYTES];
uint64_t band_hash[(E32_SCREEN_H + E32_BAND_H - 1) / E32_BAND_H];
bool writing = false;  // between startWrite and endWrite

void release_bus() {
#if E32_DISPLAY_DMA
    tft.dmaWait();
#endif
    if (writing) {
        tft.endWrite();
        writing = false;
    }
}

// rr_send_fn. The renderer writes native-endian RGB565; TFT_eSPI swaps it to panel order in
// place (setSwapBytes(true)), which is fine: the band buffer is re-rendered before reuse.
void send_band(int y, int rows, const uint16_t *cpixels, void *) {
    uint16_t *pixels = const_cast<uint16_t *>(cpixels);
#if E32_DISPLAY_DMA
    tft.dmaWait();  // the window can't move while the previous band is being sent
    tft.setAddrWindow(0, y, E32_SCREEN_W, rows);
    tft.pushPixelsDMA(pixels, (uint32_t)E32_SCREEN_W * rows);
#else
    tft.setAddrWindow(0, y, E32_SCREEN_W, rows);
    tft.pushPixels(pixels, (uint32_t)E32_SCREEN_W * rows);
#endif
}

#if E32_HAS_TOUCH && E32_TOUCH_XPT2046 && E32_TOUCH_BITBANG
// XPT2046 on its own pins (CYD: CLK 25, MOSI 32, MISO 39, CS 33, IRQ 36). Those pins belong to
// no SPI peripheral we can spare (VSPI is the SD card's, HSPI the display's), so the controller
// is clocked by hand (~0.5 MHz; the XPT2046 allows 2.5 MHz). The commands and the raw values
// are the ones TFT_eSPI's getTouchRaw/getTouchRawZ use, so the calibration means the same.
void touch_pins_init() {
    pinMode(E32_TOUCH_PIN_CS, OUTPUT);
    digitalWrite(E32_TOUCH_PIN_CS, HIGH);
    pinMode(E32_TOUCH_PIN_SCLK, OUTPUT);
    digitalWrite(E32_TOUCH_PIN_SCLK, LOW);
    pinMode(E32_TOUCH_PIN_MOSI, OUTPUT);
    digitalWrite(E32_TOUCH_PIN_MOSI, LOW);
    pinMode(E32_TOUCH_PIN_MISO, INPUT);
#if E32_TOUCH_PIN_IRQ >= 0
    pinMode(E32_TOUCH_PIN_IRQ, INPUT);
#endif
}

// One conversion: 8 command bits out, then 16 clocks in (SPI mode 0); 12-bit result.
uint16_t xpt_cmd(uint8_t cmd) {
    for (int i = 7; i >= 0; i--) {
        digitalWrite(E32_TOUCH_PIN_MOSI, (cmd >> i) & 1);
        delayMicroseconds(1);
        digitalWrite(E32_TOUCH_PIN_SCLK, HIGH);
        delayMicroseconds(1);
        digitalWrite(E32_TOUCH_PIN_SCLK, LOW);
    }
    digitalWrite(E32_TOUCH_PIN_MOSI, LOW);
    uint16_t v = 0;
    for (int i = 0; i < 16; i++) {
        delayMicroseconds(1);
        digitalWrite(E32_TOUCH_PIN_SCLK, HIGH);
        v = (uint16_t)((v << 1) | (digitalRead(E32_TOUCH_PIN_MISO) ? 1 : 0));
        delayMicroseconds(1);
        digitalWrite(E32_TOUCH_PIN_SCLK, LOW);
    }
    return (uint16_t)((v >> 3) & 0x0FFF);
}

uint16_t touch_raw_z() {
    digitalWrite(E32_TOUCH_PIN_CS, LOW);
    int z = 0xFFF + xpt_cmd(0xB0) - xpt_cmd(0xC0);  // Z1, Z2 (as TFT_eSPI getTouchRawZ)
    digitalWrite(E32_TOUCH_PIN_CS, HIGH);
    return (uint16_t)(z < 0 ? 0 : z);
}

void touch_raw_xy(uint16_t *x, uint16_t *y) {
    digitalWrite(E32_TOUCH_PIN_CS, LOW);
    xpt_cmd(0xD0);  // the first sample after switching channel is noisy (as TFT_eSPI)
    *x = xpt_cmd(0xD0);
    xpt_cmd(0x90);
    *y = xpt_cmd(0x90);  // PD bits 00: pen interrupt stays enabled
    digitalWrite(E32_TOUCH_PIN_CS, HIGH);
}
#endif

}  // namespace

namespace e32 {

bool display_init() {
#ifdef E32_BOARD_POWER_PIN
    pinMode(E32_BOARD_POWER_PIN, OUTPUT);
    digitalWrite(E32_BOARD_POWER_PIN, E32_BOARD_POWER_ON ? HIGH : LOW);
#endif
#if E32_HAS_SD && E32_SD_SHARED && E32_SD_CS >= 0
    pinMode(E32_SD_CS, OUTPUT);  // the card shares the display bus: keep it deselected
    digitalWrite(E32_SD_CS, HIGH);
#endif
#if E32_TOUCH_BITBANG
    touch_pins_init();
#endif
#ifdef E32_DISPLAY_INVERT_PROBE_PIN
    // As M5GFX Panel_M5Stack::init: drive low, then read with a pull-down. IPS panels (later
    // M5Stack Core units) hold the line high and need inversion. Done before tft.begin, which
    // uses the same pin as the panel reset.
    pinMode(E32_DISPLAY_INVERT_PROBE_PIN, OUTPUT);
    digitalWrite(E32_DISPLAY_INVERT_PROBE_PIN, LOW);
    pinMode(E32_DISPLAY_INVERT_PROBE_PIN, INPUT_PULLDOWN);
    delayMicroseconds(10);
    const bool invert = digitalRead(E32_DISPLAY_INVERT_PROBE_PIN) == HIGH;
    pinMode(E32_DISPLAY_INVERT_PROBE_PIN, OUTPUT);
    digitalWrite(E32_DISPLAY_INVERT_PROBE_PIN, HIGH);
#else
    const bool invert = E32_DISPLAY_INVERT;
#endif
    const size_t bytes = (size_t)E32_SCREEN_W * E32_BAND_H * sizeof(uint16_t);
    for (int i = 0; i < 2; i++) {
        bands[i] = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
        if (!bands[i]) {
            logf_raw("[e32] out of memory for the band buffers (2 x %u bytes)", (unsigned)bytes);
            return false;
        }
    }
    tft.begin();  // also turns the backlight on (TFT_BL / TFT_BACKLIGHT_ON build flags)
#ifdef E32_TFT_ROTATION
    tft.setRotation(E32_TFT_ROTATION);
#else
    tft.setRotation(E32_DISPLAY_ROTATION);
#endif
    tft.invertDisplay(invert);
    tft.setSwapBytes(true);  // see send_band
#if E32_DISPLAY_DMA
    tft.initDMA();
#endif
    tft.fillScreen(TFT_BLACK);
    rr_config cfg = {};
    cfg.w = E32_SCREEN_W;
    cfg.h = E32_SCREEN_H;
    cfg.band_h = E32_BAND_H;
    cfg.arena = arena;
    cfg.arena_bytes = sizeof(arena);
    cfg.band = bands[0];
    cfg.band2 = bands[1];
    cfg.band_hash = band_hash;
    cfg.skip_unchanged = true;
    rr_setup(&cfg);
#if E32_DISPLAY_PIN_BL >= 0
    pinMode(E32_DISPLAY_PIN_BL, OUTPUT);
    digitalWrite(E32_DISPLAY_PIN_BL, E32_DISPLAY_BL_ON ? HIGH : LOW);
#endif
    if (tft.width() != E32_SCREEN_W || tft.height() != E32_SCREEN_H)
        logf_raw("[e32] warning: panel is %dx%d after rotation, profile says %dx%d", (int)tft.width(),
                 (int)tft.height(), E32_SCREEN_W, E32_SCREEN_H);
    return true;
}

void display_present(RenderStats *stats) {
    if (!bands[0]) return;
    if (!writing) {
        tft.startWrite();
        writing = true;
    }
    rr_stats rs = {};
    rr_present(send_band, nullptr, &rs);
    if (stats) {
        stats->bands_total = (int)rs.bands_total;
        stats->bands_sent = (int)rs.bands_sent;
        stats->list_bytes = rs.list_bytes;
        stats->dropped = rs.dropped;
    }
    // Release the bus at the end of every frame: touch shares it and is read before the next one.
    release_bus();
}

bool display_touch_read(int *x, int *y) {
#if E32_HAS_TOUCH && E32_TOUCH_XPT2046 && (E32_TOUCH_BITBANG || defined(TOUCH_CS))
#if E32_TOUCH_BITBANG
#if E32_TOUCH_PIN_IRQ >= 0
    if (digitalRead(E32_TOUCH_PIN_IRQ) == HIGH) return false;  // pen up: skip the slow reads
#endif
    uint16_t x1, y1, x2, y2;
    if (touch_raw_z() < E32_TOUCH_Z_MIN) return false;
    touch_raw_xy(&x1, &y1);
    touch_raw_xy(&x2, &y2);
    if (abs((int)x1 - (int)x2) > E32_TOUCH_RAW_AGREE || abs((int)y1 - (int)y2) > E32_TOUCH_RAW_AGREE) return false;
    if (touch_raw_z() < E32_TOUCH_Z_MIN) return false;
#else
    release_bus();
    if (tft.getTouchRawZ() < E32_TOUCH_Z_MIN) return false;
    uint16_t x1, y1, x2, y2;
    tft.getTouchRaw(&x1, &y1);
    tft.getTouchRaw(&x2, &y2);
    if (abs((int)x1 - (int)x2) > E32_TOUCH_RAW_AGREE || abs((int)y1 - (int)y2) > E32_TOUCH_RAW_AGREE) return false;
    if (tft.getTouchRawZ() < E32_TOUCH_Z_MIN) return false;
#endif
    const int rx = (x1 + x2) / 2, ry = (y1 + y2) / 2;
    // Raw -> native (portrait) panel coordinates, as in retro_bt touchRead:
    //   px = (rawX - 350) * 320 / 3304,  py = 480 - (rawY - 303) * 480 / 3458
    int px = (rx - E32_TOUCH_RAW_X_MIN) * E32_DISPLAY_NATIVE_W / E32_TOUCH_RAW_X_SPAN;
    int py = (ry - E32_TOUCH_RAW_Y_MIN) * E32_DISPLAY_NATIVE_H / E32_TOUCH_RAW_Y_SPAN;
#if E32_TOUCH_INVERT_X
    px = E32_DISPLAY_NATIVE_W - px;
#endif
#if E32_TOUCH_INVERT_Y
    py = E32_DISPLAY_NATIVE_H - py;
#endif
    px = constrain(px, 0, E32_DISPLAY_NATIVE_W - 1);
    py = constrain(py, 0, E32_DISPLAY_NATIVE_H - 1);
    // Native -> logical. ST7796 rotation 0 is MX (x = W-1-px, y = py); rotation 1 is MV
    // (x = py, y = W-1-px); 2 and 3 are those turned 180 degrees. Only rotation 1 (and 3, from
    // retro_bt) is verified on hardware.
    int sx, sy;
    switch (E32_DISPLAY_ROTATION) {
    case 0: sx = E32_DISPLAY_NATIVE_W - 1 - px; sy = py; break;
    case 2: sx = px; sy = E32_DISPLAY_NATIVE_H - 1 - py; break;
    case 3: sx = E32_DISPLAY_NATIVE_H - 1 - py; sy = px; break;
    default: sx = py; sy = E32_DISPLAY_NATIVE_W - 1 - px; break;
    }
    if (x) *x = sx;
    if (y) *y = sy;
    return true;
#else
    (void)x;
    (void)y;
    return false;
#endif
}

}  // namespace e32
