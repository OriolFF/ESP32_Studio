/*
 * e32_render.h - per-frame draw list + band (strip) renderer for the e32.h drawing API.
 *
 * Portable C99, no allocation, no platform calls: the backend gives it memory (the draw-list
 * arena, one band buffer, the per-band hash table) and a callback that receives each finished
 * band. The wasm backend sends bands to JS; an ESP32 backend can DMA them to the panel. Using
 * this same file on both targets makes rendering (and draw-list overflow) identical.
 *
 * Written for hal/wasm; the lead may move it to a shared place (hal/common/).
 */
#ifndef E32_RENDER_H
#define E32_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include "e32.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Called once per band that must be sent: rows [y, y+rows) of the screen, rows*w pixels of
 * native-endian RGB565. The buffer is reused for the next band once this returns (a DMA
 * backend that needs double buffering gives rr_setup two band buffers, see band2). */
typedef void (*rr_send_fn)(int y, int rows, const uint16_t *pixels, void *ctx);

typedef struct {
    int       w, h;          /* logical screen size                                     */
    int       band_h;        /* rows per band                                           */
    uint8_t  *arena;         /* draw list memory (8-byte aligned)                       */
    uint32_t  arena_bytes;   /* profile hal.draw_list_bytes                             */
    uint16_t *band;          /* w*band_h pixels                                         */
    uint16_t *band2;         /* optional second band buffer (alternated), or NULL       */
    uint64_t *band_hash;     /* rr_band_count() entries, used for unchanged-band skip   */
    bool      skip_unchanged;/* skip sending bands whose commands equal the last frame's */
} rr_config;

typedef struct {
    uint32_t list_bytes;     /* draw list bytes used by the frame                       */
    uint32_t commands;       /* commands recorded                                       */
    uint32_t dropped;        /* commands dropped (overflow)                             */
    uint32_t bands_sent;     /* bands rendered + sent                                   */
    uint32_t bands_total;
    uint32_t bytes_sent;     /* pixel bytes sent (bands_sent rows * w * 2)              */
} rr_stats;

int  rr_band_count(int h, int band_h);
void rr_setup(const rr_config *cfg);

/* Recording (what the e32_* drawing functions call). */
void rr_clear(e32_color bg);
void rr_pixel(int x, int y, e32_color c);
void rr_fill_rect(int x, int y, int w, int h, e32_color c);
void rr_rect(int x, int y, int w, int h, e32_color c);
void rr_line(int x0, int y0, int x1, int y1, e32_color c);
void rr_fill_circle(int cx, int cy, int r, e32_color c);
void rr_circle(int cx, int cy, int r, e32_color c);
void rr_text(int x, int y, const char *text, e32_color fg, uint32_t bg, int scale);
int  rr_text_width(const char *text, int scale);
void rr_blit_region(const e32_image *img, int sx, int sy, int sw, int sh, int x, int y, uint32_t flags);
void rr_tilemap(const e32_tilemap *map, int x, int y, int scroll_x, int scroll_y);
void rr_set_clip(int x, int y, int w, int h);
void rr_reset_clip(void);
void rr_invalidate(void);
void rr_force_full(void);   /* next present sends every band (e.g. after a panel reset) */

/* Render the recorded frame band by band, call send for each band to transmit, then reset the
 * list (and the clip) for the next frame. Fills *stats if not NULL. */
void rr_present(rr_send_fn send, void *ctx, rr_stats *stats);

/* Current frame's usage so far (for e32_free_heap-style introspection / tests). */
uint32_t rr_list_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* E32_RENDER_H */
