// e32_input.cpp - buttons (Bluetooth pads + the profile's board buttons), axes and touch.
// Everything is sampled once per frame (input_sample, before app_frame).
#include <Arduino.h>

#include "e32_internal.h"

namespace {

struct BoardButton {
    int pin;
    uint32_t bit;
    int active_high;
    int pull;  // 0 none, 1 up, 2 down
};
#if E32_BOARD_BUTTON_COUNT > 0
const BoardButton board_buttons[] = E32_BOARD_BUTTONS;
#endif
#if E32_BOARD_ADC_BUTTON_COUNT > 0
// Analog inputs (resistor ladders): pressed while analogRead is in [min, max] (12-bit, 11 dB).
struct AdcButton {
    int pin;
    uint32_t bit;
    int min, max;
};
const AdcButton adc_buttons[] = E32_BOARD_ADC_BUTTONS;
#endif

uint32_t now_buttons = 0, prev_buttons = 0;
int16_t axes[4] = {0, 0, 0, 0};
bool touch_down = false;
int touch_x = 0, touch_y = 0;

uint32_t read_board_buttons() {
    uint32_t s = 0;
#if E32_BOARD_BUTTON_COUNT > 0
    for (const BoardButton &b : board_buttons)
        if ((digitalRead(b.pin) == HIGH) == (b.active_high != 0)) s |= b.bit;
#endif
#if E32_BOARD_ADC_BUTTON_COUNT > 0
    int last_pin = -1, raw = 0;  // entries for the same pin are listed together: one read each
    for (const AdcButton &b : adc_buttons) {
        if (b.pin != last_pin) {
            raw = analogRead(b.pin);
            last_pin = b.pin;
        }
        if (raw >= b.min && raw <= b.max) s |= b.bit;
    }
#endif
    return s;
}

}  // namespace

namespace e32 {

void input_init() {
#if E32_BOARD_BUTTON_COUNT > 0
    for (const BoardButton &b : board_buttons)
        pinMode(b.pin, b.pull == 1 ? INPUT_PULLUP : b.pull == 2 ? INPUT_PULLDOWN : INPUT);
    delay(2);
#endif
#if E32_BOARD_ADC_BUTTON_COUNT > 0
    analogReadResolution(12);
    for (const AdcButton &b : adc_buttons) {
        pinMode(b.pin, INPUT);
        analogSetPinAttenuation(b.pin, ADC_11db);
    }
#endif
    // As in the retro console: holding MENU (the BOOT button) at power-on forgets paired pads.
    const bool forget = (read_board_buttons() & E32_BTN_MENU) != 0;
#if E32_HAS_BLUEPAD32
    bt_init(forget);
#else
    (void)forget;
#endif
}

void input_sample() {
    PadState pad;
    bt_read(&pad);
    prev_buttons = now_buttons;
    now_buttons = pad.buttons | read_board_buttons();
    for (int i = 0; i < 4; i++) axes[i] = pad.connected ? pad.axis[i] : 0;
    int x, y;
    touch_down = display_touch_read(&x, &y);
    if (touch_down) {
        touch_x = x;
        touch_y = y;
    }
}

}  // namespace e32

extern "C" {

uint32_t e32_buttons(void) { return now_buttons; }
uint32_t e32_buttons_pressed(void) { return now_buttons & ~prev_buttons; }

int e32_axis(int axis) {
    if (axis < 0 || axis > 3) return 0;
    return axes[axis];
}

bool e32_touch(int *x, int *y) {
    if (!touch_down) return false;
    if (x) *x = touch_x;
    if (y) *y = touch_y;
    return true;
}

}  // extern "C"
