// touch_paint: finger painting. Pick a colour from the palette bar, paint on the canvas, tap
// "Clear" to start over. The pad / keyboard works too: arrows move a cursor, A paints,
// L / R change the colour, START clears.
//
// The HAL redraws every frame from scratch, so the picture lives in a small 4-bit canvas
// (120x72 cells of 4x4 pixels = 4320 bytes) that is turned into as few rectangles as possible
// each frame (runs merged across columns and rows). The canvas is saved to the SD card (or the
// browser's storage) when a stroke ends and loaded at start.
#include <string.h>

#include "e32.h"

static const int CELL = 4;
static const int BAR_H = 32;
static int COLS, ROWS;              // canvas size in cells
static const int MAX_COLS = 120, MAX_ROWS = 72;
static uint8_t canvas[MAX_COLS * MAX_ROWS / 2];  // 4 bits per cell, 0 = background
static uint8_t done[MAX_COLS * MAX_ROWS / 8];    // scratch: cells already covered this frame

static const e32_color PALETTE[] = {
    E32_WHITE,                 // 0: background / eraser
    E32_BLACK,  E32_RED,     E32_ORANGE, E32_YELLOW, E32_GREEN,
    E32_CYAN,   E32_BLUE,    E32_MAGENTA, E32_RGB(140, 80, 30), E32_GRAY,
};
static const int NCOLORS = sizeof(PALETTE) / sizeof(PALETTE[0]);
static const int SWATCH = 30;

static int color = 1;       // selected palette index
static int brush = 1;       // radius in cells (0..3)
static bool painting = false;
static int last_cx, last_cy;
static int cursor_x, cursor_y;  // pad cursor (screen pixels)
static bool dirty = false;      // canvas changed since the last save
static int rect_count = 0;
static bool bar_latched = false;  // a touch / A press started on the bar (act once)

static int get(int x, int y) {
    const int i = y * COLS + x;
    const uint8_t b = canvas[i >> 1];
    return (i & 1) ? (b & 0x0F) : (b >> 4);
}
static void set(int x, int y, int v) {
    if (x < 0 || y < 0 || x >= COLS || y >= ROWS) return;
    const int i = y * COLS + x;
    uint8_t &b = canvas[i >> 1];
    b = (i & 1) ? (uint8_t)((b & 0xF0) | v) : (uint8_t)((b & 0x0F) | (v << 4));
}
static bool is_done(int x, int y) { const int i = y * COLS + x; return (done[i >> 3] >> (i & 7)) & 1; }
static void mark_done(int x, int y) { const int i = y * COLS + x; done[i >> 3] |= (uint8_t)(1 << (i & 7)); }

static void stamp(int cx, int cy) {
    for (int dy = -brush; dy <= brush; dy++)
        for (int dx = -brush; dx <= brush; dx++)
            if (dx * dx + dy * dy <= brush * brush + brush) set(cx + dx, cy + dy, color);
}
static void stroke(int x0, int y0, int x1, int y1) {  // in cells, Bresenham
    const int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    const int dy = -(y1 > y0 ? y1 - y0 : y0 - y1), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        stamp(x0, y0);
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    dirty = true;
}

static void save() {
    if (e32_file_write("canvas.bin", canvas, sizeof(canvas)) < 0) e32_log("touch_paint: could not save");
    dirty = false;
}

static void clear_canvas() {
    memset(canvas, 0, sizeof(canvas));
    dirty = true;
}

void app_init(void) {
    COLS = e32_screen_w() / CELL;
    ROWS = (e32_screen_h() - BAR_H) / CELL;
    if (COLS > MAX_COLS) COLS = MAX_COLS;
    if (ROWS > MAX_ROWS) ROWS = MAX_ROWS;
    cursor_x = e32_screen_w() / 2;
    cursor_y = BAR_H + (e32_screen_h() - BAR_H) / 2;
    if (e32_file_read("canvas.bin", canvas, sizeof(canvas)) == (int32_t)sizeof(canvas))
        e32_log("touch_paint: canvas loaded");
    e32_log("touch_paint: %dx%d cells, free heap %u", COLS, ROWS, (unsigned)e32_free_heap());
}

// Bar layout: swatches from x = 4, then the brush button, then Clear at the right.
static int swatch_x(int i) { return 4 + i * (SWATCH + 4); }
static int brush_x(void) { return swatch_x(NCOLORS) + 4; }
static int clear_x(void) { return e32_screen_w() - 70; }

static void on_bar_tap(int x) {
    for (int i = 0; i < NCOLORS; i++)
        if (x >= swatch_x(i) && x < swatch_x(i) + SWATCH) color = i;
    if (x >= brush_x() && x < brush_x() + 50) brush = (brush + 1) % 4;
    if (x >= clear_x()) clear_canvas();
}

static void draw_canvas(void) {
    memset(done, 0, sizeof(done));
    rect_count = 0;
    for (int y = 0; y < ROWS; y++) {
        for (int x = 0; x < COLS; x++) {
            const int v = get(x, y);
            if (v == 0 || is_done(x, y)) continue;
            int w = 1;
            while (x + w < COLS && get(x + w, y) == v && !is_done(x + w, y)) w++;
            int h = 1;
            for (;;) {  // grow down while the whole run below matches
                if (y + h >= ROWS) break;
                bool ok = true;
                for (int i = 0; i < w && ok; i++) ok = get(x + i, y + h) == v && !is_done(x + i, y + h);
                if (!ok) break;
                h++;
            }
            for (int j = 0; j < h; j++)
                for (int i = 0; i < w; i++) mark_done(x + i, y + j);
            e32_fill_rect(x * CELL, BAR_H + y * CELL, w * CELL, h * CELL, PALETTE[v]);
            rect_count++;
            x += w - 1;
        }
    }
}

void app_frame(uint32_t dt_ms) {
    const int W = e32_screen_w(), H = e32_screen_h();
    const uint32_t pressed = e32_buttons_pressed(), held = e32_buttons();

    // ---- input ----
    int tx, ty;
    const bool touching = e32_touch(&tx, &ty);
    bool pad_paint = false;
    {
        const int step = (int)(dt_ms * 160 / 1000) + 1;
        if (held & E32_BTN_LEFT) cursor_x -= step;
        if (held & E32_BTN_RIGHT) cursor_x += step;
        if (held & E32_BTN_UP) cursor_y -= step;
        if (held & E32_BTN_DOWN) cursor_y += step;
        if (cursor_x < 0) cursor_x = 0;
        if (cursor_x > W - 1) cursor_x = W - 1;
        if (cursor_y < BAR_H) cursor_y = BAR_H;
        if (cursor_y > H - 1) cursor_y = H - 1;
        if (pressed & E32_BTN_L) color = (color + NCOLORS - 1) % NCOLORS;
        if (pressed & E32_BTN_R) color = (color + 1) % NCOLORS;
        if (pressed & E32_BTN_B) brush = (brush + 1) % 4;
        if (pressed & E32_BTN_START) clear_canvas();
        pad_paint = (held & E32_BTN_A) != 0;
    }
    const bool down = touching || pad_paint;
    const int px = touching ? tx : cursor_x, py = touching ? ty : cursor_y;
    if (down && py < BAR_H) {
        if (!bar_latched && !painting) on_bar_tap(px);
        bar_latched = true;
    } else if (down && !bar_latched) {
        const int cx = px / CELL, cy = (py - BAR_H) / CELL;
        if (!painting) { last_cx = cx; last_cy = cy; }
        stroke(last_cx, last_cy, cx, cy);
        last_cx = cx;
        last_cy = cy;
        painting = true;
    } else if (!down) {
        if (dirty) save();  // a stroke just ended, or Clear
        painting = false;
        bar_latched = false;
    }

    // ---- draw ----
    e32_clear(PALETTE[0]);

    e32_fill_rect(0, 0, W, BAR_H, E32_DARKGRAY);
    for (int i = 0; i < NCOLORS; i++) {
        e32_fill_rect(swatch_x(i), 2, SWATCH, BAR_H - 4, PALETTE[i]);
        if (i == color) {
            e32_draw_rect(swatch_x(i) - 2, 0, SWATCH + 4, BAR_H, E32_WHITE);
            e32_draw_rect(swatch_x(i) - 1, 1, SWATCH + 2, BAR_H - 2, E32_BLACK);
        }
    }
    const int bx = brush_x();
    e32_draw_rect(bx, 2, 50, BAR_H - 4, E32_GRAY);
    e32_fill_circle(bx + 25, BAR_H / 2, brush * CELL + CELL / 2, PALETTE[color == 0 ? 1 : color]);
    e32_fill_rect(clear_x(), 2, 66, BAR_H - 4, E32_RED);
    e32_draw_text(clear_x() + 3, 8, "Clear", E32_WHITE, E32_NO_BG, 2);

    draw_canvas();  // after the bar: if the draw list ever fills up, the canvas loses, not the UI
    if (rect_count == 0) e32_draw_text(W / 2 - e32_text_width("Touch to paint", 2) / 2, H / 2, "Touch to paint", E32_GRAY, E32_NO_BG, 2);
    if (!touching && e32_has(E32_CAP_PAD)) {  // pad cursor
        e32_draw_circle(cursor_x, cursor_y, brush * CELL + CELL, E32_BLACK);
        e32_draw_pixel(cursor_x, cursor_y, E32_BLACK);
    }
}
