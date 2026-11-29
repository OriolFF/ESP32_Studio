/* e32_draw_api.c - the e32.h drawing functions, recorded into the shared draw list
 * (e32_render.c). Shared by every HAL backend. */
#include "e32.h"
#include "e32_render.h"


void e32_clear(e32_color bg) { rr_clear(bg); }
void e32_draw_pixel(int x, int y, e32_color c) { rr_pixel(x, y, c); }
void e32_fill_rect(int x, int y, int w, int h, e32_color c) { rr_fill_rect(x, y, w, h, c); }
void e32_draw_rect(int x, int y, int w, int h, e32_color c) { rr_rect(x, y, w, h, c); }
void e32_draw_line(int x0, int y0, int x1, int y1, e32_color c) { rr_line(x0, y0, x1, y1, c); }
void e32_fill_circle(int cx, int cy, int r, e32_color c) { rr_fill_circle(cx, cy, r, c); }
void e32_draw_circle(int cx, int cy, int r, e32_color c) { rr_circle(cx, cy, r, c); }
void e32_draw_text(int x, int y, const char *text, e32_color fg, uint32_t bg, int scale) {
    rr_text(x, y, text, fg, bg, scale);
}
int e32_text_width(const char *text, int scale) { return rr_text_width(text, scale); }
void e32_blit(const e32_image *img, int x, int y, uint32_t flags) {
    if (img) rr_blit_region(img, 0, 0, img->w, img->h, x, y, flags);
}
void e32_blit_region(const e32_image *img, int sx, int sy, int sw, int sh, int x, int y, uint32_t flags) {
    rr_blit_region(img, sx, sy, sw, sh, x, y, flags);
}
void e32_set_clip(int x, int y, int w, int h) { rr_set_clip(x, y, w, h); }
void e32_reset_clip(void) { rr_reset_clip(); }
void e32_invalidate(void) { rr_invalidate(); }
void e32_draw_tilemap(const e32_tilemap *map, int x, int y, int scroll_x, int scroll_y) {
    rr_tilemap(map, x, y, scroll_x, scroll_y);
}
