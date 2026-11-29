// Deterministic drawing of every primitive (pixel tests + band-height invariance).
#include "e32.h"

static const e32_color pal[4] = {E32_RED, E32_GREEN, E32_BLUE, E32_WHITE};
// 4x2 PAL4 image: row0 = 0 1 2 3, row1 = 3 2 1 0
static const uint8_t pal4px[] = {0x01, 0x23, 0x32, 0x10};
static const e32_image img4 = {4, 2, E32_FMT_PAL4, 0, pal4px, pal, 3 /* white transparent */};
static const uint16_t rgbpx[] = {E32_RED, E32_GREEN, E32_BLUE, E32_MAGENTA};
static const e32_image img565 = {2, 2, E32_FMT_RGB565, 0, rgbpx, 0, E32_NO_TRANSPARENT};
// 2 tiles of 2x2 side by side (PAL8)
static const uint8_t tilepx[] = {0, 0, 1, 1, 0, 0, 1, 1};
static const e32_image tiles = {4, 2, E32_FMT_PAL8, 0, tilepx, pal, E32_NO_TRANSPARENT};
static const uint16_t mapidx[] = {0, 1, E32_TILE_EMPTY, 1};
static const e32_tilemap tmap = {&tiles, 2, 2, 2, 2, mapidx};

void app_init(void) { e32_log("shapes %dx%d", e32_screen_w(), e32_screen_h()); }

void app_frame(uint32_t dt) {
    (void)dt;
    e32_clear(E32_DARKGRAY);
    e32_fill_rect(10, 10, 20, 30, E32_RED);          // (10..29, 10..39)
    e32_draw_rect(40, 10, 20, 30, E32_GREEN);        // outline
    e32_draw_line(70, 10, 100, 40, E32_BLUE);        // diagonal crossing bands
    e32_draw_line(0, 50, 479, 51, E32_YELLOW);       // long shallow line
    e32_fill_circle(150, 30, 20, E32_CYAN);
    e32_draw_circle(200, 30, 20, E32_MAGENTA);
    e32_draw_text(250, 12, "Band\nTest?", E32_WHITE, E32_BLUE, 3);   // crosses band rows 16/32
    e32_draw_text(250, 70, "\x01~", E32_WHITE, E32_NO_BG, 1);
    e32_blit(&img4, 10, 60, 0);
    e32_blit(&img4, 20, 60, E32_FLIP_X | E32_FLIP_Y);
    e32_blit_region(&img565, 1, 0, 1, 2, 30, 60, 0);
    e32_blit(&img565, -1, 70, 0);                    // clipped on the left
    e32_draw_tilemap(&tmap, 40, 60, 0, 0);
    e32_set_clip(300, 100, 50, 50);
    e32_fill_rect(0, 0, 480, 320, E32_ORANGE);       // only the clip gets orange
    e32_draw_line(300, 100, 400, 200, E32_BLACK);
    e32_reset_clip();
    e32_draw_pixel(479, 319, E32_WHITE);
    e32_draw_pixel(480, 0, E32_WHITE);               // off screen, ignored
}
