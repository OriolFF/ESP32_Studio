// Board probe for tests/boards: logs what the HAL reports for the board and draws markers on
// the four corners, so the test can check the logical resolution end to end.
#include "e32.h"

void app_init(void) {
    e32_log("probe %s %s %dx%d caps touch=%d pad=%d buttons=%d audio=%d storage=%d psram=%d",
            e32_board_id(), e32_board_name(), e32_screen_w(), e32_screen_h(), e32_has(E32_CAP_TOUCH),
            e32_has(E32_CAP_PAD), e32_has(E32_CAP_BUTTONS), e32_has(E32_CAP_AUDIO), e32_has(E32_CAP_STORAGE),
            e32_has(E32_CAP_PSRAM));
}

void app_frame(uint32_t dt_ms) {
    (void)dt_ms;
    const int W = e32_screen_w(), H = e32_screen_h();
    e32_clear(E32_BLACK);
    e32_draw_pixel(0, 0, E32_RED);
    e32_draw_pixel(W - 1, 0, E32_GREEN);
    e32_draw_pixel(0, H - 1, E32_BLUE);
    e32_draw_pixel(W - 1, H - 1, E32_WHITE);
    e32_fill_rect(W / 2 - 2, H / 2 - 2, 4, 4, E32_YELLOW);
}
