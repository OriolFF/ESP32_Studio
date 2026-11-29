// Internal interfaces between the parts of the ESP32 HAL (not part of the app API).
#ifndef E32_INTERNAL_H
#define E32_INTERNAL_H

#include <stdint.h>
#include "e32.h"
#include "e32_board.h"

// Optional board settings. e32_board.h only defines these when the profile uses them; the rest
// come from the profile's build_flags (-D...) until the schema has fields for them:
//   E32_TFT_ROTATION=<0..7>          TFT_eSPI setRotation value when it differs from
//                                    display.rotation (4..7 are TFT_eSPI's mirrored modes)
//   E32_DISPLAY_INVERT_PROBE_PIN=<g> decide invertDisplay at boot from this pin, as M5GFX does
//                                    on the M5Stack Core (GPIO33 reads HIGH on IPS panels)
//   E32_BOARD_POWER_PIN=<g>          driven to E32_BOARD_POWER_ON (default 1) first thing at boot
//                                    (T-Display-S3: GPIO15 powers the panel on battery)
#ifndef E32_TOUCH_BITBANG
#define E32_TOUCH_BITBANG 0
#endif
#ifndef E32_BOARD_ADC_BUTTON_COUNT
#define E32_BOARD_ADC_BUTTON_COUNT 0
#endif
#ifndef E32_SD_SHARED
#define E32_SD_SHARED 0
#endif
#ifndef E32_BOARD_POWER_ON
#define E32_BOARD_POWER_ON 1
#endif

namespace e32 {

// ---- frame stats (filled by display_present from the shared renderer, hal/common) ----
struct RenderStats {
    int bands_total;
    int bands_sent;
    uint32_t list_bytes;   // draw list bytes used this frame
    uint32_t dropped;      // commands dropped (draw list full)
};

// ---- display + touch (e32_display.cpp) ----
bool display_init();
void display_present(RenderStats *stats);  // renders the draw list (rr_present) and sends it (DMA)
bool display_touch_read(int *x, int *y);   // releases the bus first

// ---- input (e32_input.cpp) ----
void input_init();
void input_sample();  // once per frame, before app_frame

// ---- Bluetooth pads (bt_pad.cpp) ----
struct PadState {
    uint32_t buttons;     // e32_button mask, OR of all pads
    int16_t axis[4];      // first pad with analog data
    uint8_t connected;
};
void bt_init(bool forget_keys);
void bt_read(PadState *out);

// ---- storage (e32_storage.cpp) ----
void storage_init();
bool storage_ready();

// ---- audio (e32_audio.cpp) ----
void audio_init();

// ---- core (e32_core.cpp) ----
void logf_raw(const char *fmt, ...) E32_PRINTF(1, 2);

}  // namespace e32

// Called from the app_main.ino template.
void e32_esp32_setup();
void e32_esp32_loop();

#endif
