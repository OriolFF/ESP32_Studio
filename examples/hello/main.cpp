// hello: a bouncing ball. Arrows / d-pad nudge it, A changes its colour, touch moves it.
#include "e32.h"

static float bx, by;            // ball centre
static float vx = 120, vy = 90; // pixels per second
static const int R = 14;
static e32_color ball_color = E32_RED;

void app_init(void) {
    bx = e32_screen_w() / 2.0f;
    by = e32_screen_h() / 2.0f;
    e32_log("hello on %s (%dx%d), free heap %u", e32_board_name(), e32_screen_w(), e32_screen_h(),
            (unsigned)e32_free_heap());
}

void app_frame(uint32_t dt_ms) {
    const float dt = dt_ms / 1000.0f;
    const int W = e32_screen_w(), H = e32_screen_h();
    uint32_t b = e32_buttons();
    if (b & E32_BTN_LEFT)  vx -= 200 * dt;
    if (b & E32_BTN_RIGHT) vx += 200 * dt;
    if (b & E32_BTN_UP)    vy -= 200 * dt;
    if (b & E32_BTN_DOWN)  vy += 200 * dt;
    if (e32_buttons_pressed() & E32_BTN_A) ball_color = (e32_color)(e32_random() | 0x8410);

    int tx, ty;
    if (e32_touch(&tx, &ty)) { bx = (float)tx; by = (float)ty; }

    bx += vx * dt;
    by += vy * dt;
    if (bx < R)     { bx = R;     vx = -vx; }
    if (bx > W - R) { bx = W - R; vx = -vx; }
    if (by < R)     { by = R;     vy = -vy; }
    if (by > H - R) { by = H - R; vy = -vy; }

    e32_clear(E32_RGB(16, 24, 48));
    e32_fill_circle((int)bx, (int)by, R, ball_color);
    e32_draw_text(8, 8, "Hello, esp32_dev!", E32_WHITE, E32_NO_BG, 2);
}
