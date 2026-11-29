/* Empty backend: every e32.h function with a trivial body. Used only by the Phase 0 contract
 * check (tests/contract/check.mjs) to prove e32.h compiles and links for both targets. */
#include "e32.h"

int e32_screen_w(void) { return 480; }
int e32_screen_h(void) { return 320; }
const char *e32_board_name(void) { return "stub"; }
const char *e32_board_id(void) { return "stub"; }
bool e32_has(uint32_t caps) { (void)caps; return false; }
int e32_target(void) { return 0; }
uint32_t e32_free_heap(void) { return 0; }

void e32_clear(e32_color bg) { (void)bg; }
void e32_draw_pixel(int x, int y, e32_color c) { (void)x; (void)y; (void)c; }
void e32_fill_rect(int x, int y, int w, int h, e32_color c) { (void)x; (void)y; (void)w; (void)h; (void)c; }
void e32_draw_rect(int x, int y, int w, int h, e32_color c) { (void)x; (void)y; (void)w; (void)h; (void)c; }
void e32_draw_line(int x0, int y0, int x1, int y1, e32_color c) { (void)x0; (void)y0; (void)x1; (void)y1; (void)c; }
void e32_fill_circle(int cx, int cy, int r, e32_color c) { (void)cx; (void)cy; (void)r; (void)c; }
void e32_draw_circle(int cx, int cy, int r, e32_color c) { (void)cx; (void)cy; (void)r; (void)c; }
void e32_draw_text(int x, int y, const char *t, e32_color fg, uint32_t bg, int s) { (void)x; (void)y; (void)t; (void)fg; (void)bg; (void)s; }
int e32_text_width(const char *t, int s) { (void)t; (void)s; return 0; }
void e32_blit(const e32_image *img, int x, int y, uint32_t f) { (void)img; (void)x; (void)y; (void)f; }
void e32_blit_region(const e32_image *img, int sx, int sy, int sw, int sh, int x, int y, uint32_t f) { (void)img; (void)sx; (void)sy; (void)sw; (void)sh; (void)x; (void)y; (void)f; }
void e32_set_clip(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void e32_reset_clip(void) {}
void e32_invalidate(void) {}
void e32_draw_tilemap(const e32_tilemap *m, int x, int y, int sx, int sy) { (void)m; (void)x; (void)y; (void)sx; (void)sy; }

uint32_t e32_buttons(void) { return 0; }
uint32_t e32_buttons_pressed(void) { return 0; }
int e32_axis(int axis) { (void)axis; return 0; }
bool e32_touch(int *x, int *y) { (void)x; (void)y; return false; }

uint32_t e32_millis(void) { return 0; }
uint32_t e32_micros(void) { return 0; }
void e32_set_target_fps(int fps) { (void)fps; }
uint32_t e32_random(void) { return 4; }
void e32_random_seed(uint32_t seed) { (void)seed; }

int32_t e32_file_read(const char *n, void *b, uint32_t m) { (void)n; (void)b; (void)m; return -1; }
int32_t e32_file_write(const char *n, const void *d, uint32_t l) { (void)n; (void)d; (void)l; return -1; }
int32_t e32_file_size(const char *n) { (void)n; return -1; }
bool e32_file_remove(const char *n) { (void)n; return false; }

void e32_tone(uint32_t f, uint32_t ms) { (void)f; (void)ms; }
void e32_tone_stop(void) {}
void e32_play_samples(const uint8_t *p, uint32_t l, uint32_t r) { (void)p; (void)l; (void)r; }
bool e32_audio_busy(void) { return false; }
void e32_set_volume(uint8_t v) { (void)v; }

void e32_log(const char *fmt, ...) { (void)fmt; }

/* Host loop for the link test. */
#ifdef E32_STUB_MAIN
int main(void) { app_init(); app_frame(0); return 0; }
#endif
