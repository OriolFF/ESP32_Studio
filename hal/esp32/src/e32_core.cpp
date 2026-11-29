// e32_core.cpp - HAL start-up, the frame loop, board info, time, randomness and the log.
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <stdarg.h>
#include <stdio.h>

#include "e32_internal.h"

namespace {

uint32_t frame_us = 1000000 / 60;
uint32_t next_frame = 0;
uint32_t last_frame_ms = 0;
bool first_frame = true;
uint32_t rng = 0x9E3779B9u;
bool hal_ok = false;

#ifdef E32_FPS_LOG
struct {
    uint32_t t0, frames, app_us, render_us, bands_sent, bands_total, list_max;
} fps;
#endif

void vlog(const char *fmt, va_list ap) {
    char line[256];
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
    if (n > 0 && line[n - 1] == '\n') line[--n] = 0;
    Serial.println(line);
}

}  // namespace

namespace e32 {
void logf_raw(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}
}  // namespace e32

void e32_esp32_setup() {
    Serial.begin(E32_SERIAL_BAUD);
    setCpuFrequencyMhz(E32_CPU_MHZ);
    rng = esp_random();
    if (!rng) rng = 0x9E3779B9u;
    e32::logf_raw("[e32] %s (%s), app \"%s\", %dx%d, E32 API %d", E32_BOARD_NAME, E32_BOARD_ID, E32_APP_NAME,
                  E32_SCREEN_W, E32_SCREEN_H, E32_API_VERSION);
    // Display first: its two DMA band buffers need contiguous DMA-capable RAM before Bluetooth.
    hal_ok = e32::display_init();
    e32::audio_init();
    e32::storage_init();
    e32::input_init();
    e32::logf_raw("[e32] ready, free heap %u (largest block %u)", (unsigned)esp_get_free_heap_size(),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    app_init();
    {   // app_init gets its own present, like the wasm backend
        e32::RenderStats st = {};
        e32::display_present(&st);
    }
    next_frame = micros();
#ifdef E32_FPS_LOG
    fps = {};
    fps.t0 = millis();
#endif
}

void e32_esp32_loop() {
    if (!hal_ok) {
        delay(1000);
        return;
    }
    // Frame pacing: wait for the slot, without building up debt when a frame runs long.
    const uint32_t now_us = micros();
    int32_t wait = (int32_t)(next_frame - now_us);
    if (wait > 0) {
        if (wait > 2000) vTaskDelay(pdMS_TO_TICKS((wait - 1000) / 1000));
        while ((int32_t)(next_frame - micros()) > 0) {
        }
    }
    next_frame += frame_us;
    if ((int32_t)(micros() - next_frame) > (int32_t)frame_us) next_frame = micros();

    const uint32_t now_ms = millis();
    const uint32_t dt = first_frame ? 0 : now_ms - last_frame_ms;
    first_frame = false;
    last_frame_ms = now_ms;

    e32::input_sample();
#ifdef E32_FPS_LOG
    const uint32_t t0 = micros();
#endif
    app_frame(dt);
#ifdef E32_FPS_LOG
    const uint32_t t1 = micros();
#endif
    e32::RenderStats st = {};
    e32::display_present(&st);
    if (st.dropped)
        e32::logf_raw("[e32] warning: draw list full (%u bytes), %u draw calls dropped this frame",
                      (unsigned)E32_DRAW_LIST_BYTES, (unsigned)st.dropped);
#ifdef E32_FPS_LOG
    const uint32_t t2 = micros();
    fps.frames++;
    fps.app_us += t1 - t0;
    fps.render_us += t2 - t1;
    fps.bands_sent += st.bands_sent;
    fps.bands_total += st.bands_total;
    if (st.list_bytes > fps.list_max) fps.list_max = st.list_bytes;
    const uint32_t el = millis() - fps.t0;
    if (el >= 1000) {
        const uint32_t f = fps.frames ? fps.frames : 1;
        e32::logf_raw("[e32] fps %.1f  app %.2f ms  render+send %.2f ms  bands %u/%u  list %u B  heap %u",
                      fps.frames * 1000.0f / el, fps.app_us / 1000.0f / f, fps.render_us / 1000.0f / f,
                      (unsigned)fps.bands_sent, (unsigned)fps.bands_total, (unsigned)fps.list_max,
                      (unsigned)esp_get_free_heap_size());
        fps = {};
        fps.t0 = millis();
    }
#endif
}

extern "C" {

int e32_screen_w(void) { return E32_SCREEN_W; }
int e32_screen_h(void) { return E32_SCREEN_H; }
const char *e32_board_name(void) { return E32_BOARD_NAME; }
const char *e32_board_id(void) { return E32_BOARD_ID; }
int e32_target(void) { return E32_TARGET_ESP32; }

bool e32_has(uint32_t caps) {
    uint32_t have = 0;
    if (E32_HAS_TOUCH) have |= E32_CAP_TOUCH;
    if (E32_HAS_BLUEPAD32) have |= E32_CAP_PAD;
    if (E32_BOARD_BUTTON_COUNT > 0 || E32_BOARD_ADC_BUTTON_COUNT > 0) have |= E32_CAP_BUTTONS;
    if (E32_HAS_AUDIO) have |= E32_CAP_AUDIO;
    if (e32::storage_ready()) have |= E32_CAP_STORAGE;
    if (E32_HAS_PSRAM) have |= E32_CAP_PSRAM;
    return (have & caps) == caps;
}

uint32_t e32_free_heap(void) { return esp_get_free_heap_size(); }

uint32_t e32_millis(void) { return millis(); }
uint32_t e32_micros(void) { return micros(); }

void e32_set_target_fps(int f) {
    if (f < 1) f = 1;
    if (f > 60) f = 60;
    frame_us = 1000000u / (uint32_t)f;
}

uint32_t e32_random(void) {  // xorshift32
    uint32_t x = rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return rng = x;
}

void e32_random_seed(uint32_t seed) { rng = seed ? seed : 0x9E3779B9u; }

void e32_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}

}  // extern "C"
