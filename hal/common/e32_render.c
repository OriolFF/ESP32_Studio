/*
 * e32_render.c - draw list + band renderer. See e32_render.h.
 *
 * Draw list layout: a sequence of commands, each starting with rr_hdr. Geometry that is cheap
 * to clip (rectangles, blits) is clipped at record time; everything else is clipped at replay
 * against the clip state (OP_CLIP commands, replayed in order) and the band rows.
 * hdr.y0..y1 is the command's row range (inclusive) after clipping, used to skip commands
 * that do not touch a band. State commands (clip, image) use the full range.
 */
#include "e32_render.h"

#include <string.h>

#include "font6x8.h"

enum {
    OP_CLIP = 1,
    OP_IMAGE,
    OP_PIXEL,
    OP_FILL,
    OP_RECT,
    OP_LINE,
    OP_FCIRCLE,
    OP_CIRCLE,
    OP_TEXT,
    OP_BLIT
};

#define RR_ALIGN (sizeof(void *) > 4 ? 8u : 4u)
#define RR_STATE_Y0 (-32768)
#define RR_STATE_Y1 32767

typedef struct {
    uint8_t  op;
    uint8_t  flags;
    uint16_t size;   /* total bytes incl. header, multiple of RR_ALIGN */
    int16_t  y0, y1; /* rows touched, inclusive */
} rr_hdr;

typedef struct { rr_hdr h; int16_t x0, y0, x1, y1; } cmd_clip;            /* exclusive x1,y1 */
typedef struct {
    rr_hdr h;
    const void *pixels;
    const e32_color *palette;
    int32_t transparent;
    uint16_t w, ih;
    uint8_t format, pad[3];
} cmd_image;
typedef struct { rr_hdr h; int16_t x; uint16_t c; } cmd_pixel;
typedef struct { rr_hdr h; int16_t x0, x1; uint16_t c, pad; } cmd_fill;    /* inclusive x */
typedef struct { rr_hdr h; int32_t x0, y0, x1, y1; uint16_t c, pad; } cmd_geom; /* rect/line, inclusive */
typedef struct { rr_hdr h; int32_t cx, cy, r; uint16_t c, pad; } cmd_circle;
typedef struct { rr_hdr h; int32_t x, y; uint16_t fg, bg; uint8_t scale, has_bg; uint16_t len; } cmd_text; /* + chars */
typedef struct { rr_hdr h; int16_t x, y, sx, sy, sw, sh; } cmd_blit;       /* flags in h.flags */

static struct {
    rr_config cfg;
    int       nbands;
    uint32_t  used;
    uint32_t  commands, dropped;
    bool      overflow;
    bool      invalidate;
    bool      force;          /* hashes not valid yet */
    e32_color bg;
    /* recording-time clip, exclusive bounds */
    int       cx0, cy0, cx1, cy1;
    /* last OP_IMAGE recorded this frame */
    bool      have_img;
    cmd_image img;
} R;

/* ---------------------------------------------------------------------------------------- */

int rr_band_count(int h, int band_h) {
    if (band_h <= 0) return 0;
    return (h + band_h - 1) / band_h;
}

static void reset_frame(void) {
    R.used = 0;
    R.commands = 0;
    R.dropped = 0;
    R.overflow = false;
    R.invalidate = false;
    R.have_img = false;
    R.cx0 = 0;
    R.cy0 = 0;
    R.cx1 = R.cfg.w;
    R.cy1 = R.cfg.h;
}

void rr_setup(const rr_config *cfg) {
    memset(&R, 0, sizeof R);
    R.cfg = *cfg;
    if (R.cfg.band_h < 1) R.cfg.band_h = 1;
    if (R.cfg.band_h > R.cfg.h) R.cfg.band_h = R.cfg.h;
    R.nbands = rr_band_count(R.cfg.h, R.cfg.band_h);
    R.force = true;
    R.bg = E32_BLACK;
    reset_frame();
}

void rr_force_full(void) { R.force = true; }
void rr_invalidate(void) { R.invalidate = true; }
uint32_t rr_list_bytes(void) { return R.used; }

static void *alloc_cmd(uint32_t size, uint8_t op, int y0, int y1) {
    size = (size + RR_ALIGN - 1) & ~(uint32_t)(RR_ALIGN - 1);
    if (R.overflow || size > 0xFFFFu || R.used + size > R.cfg.arena_bytes) {
        R.overflow = true;
        R.dropped++;
        return 0;
    }
    rr_hdr *h = (rr_hdr *)(R.cfg.arena + R.used);
    R.used += size;
    R.commands++;
    h->op = op;
    h->flags = 0;
    h->size = (uint16_t)size;
    h->y0 = (int16_t)y0;
    h->y1 = (int16_t)y1;
    return h;
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

/* Clamp a 64-bit range [a, b] (inclusive) to the clip on one axis; false if empty. */
static bool clip_range(long long a, long long b, int lo, int hi_excl, int *oa, int *ob) {
    if (a > b) { long long t = a; a = b; b = t; }
    if (b < lo || a >= hi_excl) return false;
    *oa = (int)(a < lo ? lo : a);
    *ob = (int)(b >= hi_excl ? hi_excl - 1 : b);
    return true;
}

/* ---------------------------------------------------------------------------------------- */
/* Recording                                                                               */

void rr_clear(e32_color bg) { R.bg = bg; }

void rr_pixel(int x, int y, e32_color c) {
    if (x < R.cx0 || x >= R.cx1 || y < R.cy0 || y >= R.cy1) return;
    cmd_pixel *k = (cmd_pixel *)alloc_cmd(sizeof *k, OP_PIXEL, y, y);
    if (!k) return;
    k->x = (int16_t)x;
    k->c = c;
}

void rr_fill_rect(int x, int y, int w, int h, e32_color c) {
    if (w <= 0 || h <= 0) return;
    int x0, x1, y0, y1;
    if (!clip_range(x, (long long)x + w - 1, R.cx0, R.cx1, &x0, &x1)) return;
    if (!clip_range(y, (long long)y + h - 1, R.cy0, R.cy1, &y0, &y1)) return;
    cmd_fill *k = (cmd_fill *)alloc_cmd(sizeof *k, OP_FILL, y0, y1);
    if (!k) return;
    k->x0 = (int16_t)x0;
    k->x1 = (int16_t)x1;
    k->c = c;
    k->pad = 0;
}

static void *record_geom(uint8_t op, long long bx0, long long by0, long long bx1, long long by1) {
    int a, b, y0, y1;
    if (!clip_range(bx0, bx1, R.cx0, R.cx1, &a, &b)) return 0;
    if (!clip_range(by0, by1, R.cy0, R.cy1, &y0, &y1)) return 0;
    (void)a; (void)b;
    uint32_t size = (op == OP_FCIRCLE || op == OP_CIRCLE) ? sizeof(cmd_circle) : sizeof(cmd_geom);
    return alloc_cmd(size, op, y0, y1);
}

void rr_rect(int x, int y, int w, int h, e32_color c) {
    if (w <= 0 || h <= 0) return;
    long long x1 = (long long)x + w - 1, y1 = (long long)y + h - 1;
    /* Reject when the clip lies entirely inside the outline (nothing visible). */
    if (x < R.cx0 && x1 >= R.cx1 && y < R.cy0 && y1 >= R.cy1) return;
    cmd_geom *k = (cmd_geom *)record_geom(OP_RECT, x, y, x1, y1);
    if (!k) return;
    /* Clamp far-away edges just outside the clip so they fit int32 arithmetic. */
    k->x0 = x < R.cx0 - 1 ? R.cx0 - 1 : x;
    k->y0 = y < R.cy0 - 1 ? R.cy0 - 1 : y;
    k->x1 = x1 > R.cx1 ? R.cx1 : (int32_t)x1;
    k->y1 = y1 > R.cy1 ? R.cy1 : (int32_t)y1;
    k->c = c;
    k->pad = 0;
}

/* Cohen-Sutherland clip of a line to [lo, hi] (inclusive) on both axes, for lines with absurd
 * coordinates only (normal lines keep their exact Bresenham pattern). */
static int outcode(long long x, long long y, long long lo_x, long long lo_y, long long hi_x, long long hi_y) {
    int c = 0;
    if (x < lo_x) c |= 1; else if (x > hi_x) c |= 2;
    if (y < lo_y) c |= 4; else if (y > hi_y) c |= 8;
    return c;
}

static bool clip_line_far(long long *x0, long long *y0, long long *x1, long long *y1, int w, int h) {
    const long long lx = -1, ly = -1, hx = w, hy = h;
    int c0 = outcode(*x0, *y0, lx, ly, hx, hy), c1 = outcode(*x1, *y1, lx, ly, hx, hy);
    for (int iter = 0; iter < 8; iter++) {
        if (!(c0 | c1)) return true;
        if (c0 & c1) return false;
        int c = c0 ? c0 : c1;
        long long x = 0, y = 0, dx = *x1 - *x0, dy = *y1 - *y0;
        if (c & 8) { y = hy; x = *x0 + dx * (hy - *y0) / dy; }
        else if (c & 4) { y = ly; x = *x0 + dx * (ly - *y0) / dy; }
        else if (c & 2) { x = hx; y = *y0 + dy * (hx - *x0) / dx; }
        else { x = lx; y = *y0 + dy * (lx - *x0) / dx; }
        if (c == c0) { *x0 = x; *y0 = y; c0 = outcode(x, y, lx, ly, hx, hy); }
        else { *x1 = x; *y1 = y; c1 = outcode(x, y, lx, ly, hx, hy); }
    }
    return false;
}

void rr_line(int x0, int y0, int x1, int y1, e32_color c) {
    long long a = x0, b = y0, e = x1, f = y1;
    const long long LIM = 16384;
    if (a < -LIM || a > LIM || b < -LIM || b > LIM || e < -LIM || e > LIM || f < -LIM || f > LIM) {
        if (!clip_line_far(&a, &b, &e, &f, R.cfg.w, R.cfg.h)) return;
    }
    cmd_geom *k = (cmd_geom *)record_geom(OP_LINE, a < e ? a : e, b < f ? b : f, a < e ? e : a, b < f ? f : b);
    if (!k) return;
    k->x0 = (int32_t)a;
    k->y0 = (int32_t)b;
    k->x1 = (int32_t)e;
    k->y1 = (int32_t)f;
    k->c = c;
    k->pad = 0;
}

static void record_circle(uint8_t op, int cx, int cy, int r, e32_color c) {
    if (r < 0) return;
    if (r > 32767) r = 32767;
    cmd_circle *k = (cmd_circle *)record_geom(op, (long long)cx - r, (long long)cy - r,
                                              (long long)cx + r, (long long)cy + r);
    if (!k) return;
    k->cx = cx;
    k->cy = cy;
    k->r = r;
    k->c = c;
    k->pad = 0;
}

void rr_fill_circle(int cx, int cy, int r, e32_color c) { record_circle(OP_FCIRCLE, cx, cy, r, c); }
void rr_circle(int cx, int cy, int r, e32_color c) { record_circle(OP_CIRCLE, cx, cy, r, c); }

static int clamp_scale(int s) { return s < 1 ? 1 : (s > 8 ? 8 : s); }

int rr_text_width(const char *text, int scale) {
    if (!text) return 0;
    scale = clamp_scale(scale);
    int best = 0, cur = 0;
    for (const char *p = text; *p; p++) {
        if (*p == '\n') { cur = 0; continue; }
        if (++cur > best) best = cur;
    }
    return best * E32_FONT_W * scale;
}

void rr_text(int x, int y, const char *text, e32_color fg, uint32_t bg, int scale) {
    if (!text || !*text) return;
    scale = clamp_scale(scale);
    size_t n = strlen(text);
    if (n > 4000) n = 4000;
    int lines = 1, best = 0, cur = 0;
    for (size_t i = 0; i < n; i++) {
        if (text[i] == '\n') { lines++; cur = 0; continue; }
        if (++cur > best) best = cur;
    }
    long long w = (long long)best * E32_FONT_W * scale, h = (long long)lines * E32_FONT_H * scale;
    bool has_bg = !(bg & E32_NO_BG);
    if (w == 0) return;
    int a, b, y0, y1;
    if (!clip_range(x, x + w - 1, R.cx0, R.cx1, &a, &b)) return;
    if (!clip_range(y, y + h - 1, R.cy0, R.cy1, &y0, &y1)) return;
    cmd_text *k = (cmd_text *)alloc_cmd((uint32_t)(sizeof *k + n), OP_TEXT, y0, y1);
    if (!k) return;
    k->x = x;
    k->y = y;
    k->fg = fg;
    k->bg = (uint16_t)bg;
    k->scale = (uint8_t)scale;
    k->has_bg = has_bg;
    k->len = (uint16_t)n;
    memcpy(k + 1, text, n);
    /* zero the padding so band hashes are stable */
    uint8_t *end = (uint8_t *)k + k->h.size;
    memset((uint8_t *)(k + 1) + n, 0, (size_t)(end - ((uint8_t *)(k + 1) + n)));
}

/* Clip one axis of a blit. s/n: source start/length, pos: screen start. */
static bool clip_axis(int *s, int *n, int *pos, int src_len, int lo, int hi, bool flip) {
    int k;
    if ((k = 0 - *s) > 0) { *s += k; *n -= k; if (!flip) *pos += k; }
    if ((k = *s + *n - src_len) > 0) { *n -= k; if (flip) *pos += k; }
    if (*n <= 0) return false;
    if ((k = lo - *pos) > 0) { *pos += k; *n -= k; if (!flip) *s += k; }
    if ((k = *pos + *n - hi) > 0) { *n -= k; if (flip) *s += k; }
    return *n > 0;
}

void rr_blit_region(const e32_image *img, int sx, int sy, int sw, int sh, int x, int y, uint32_t flags) {
    if (!img || !img->pixels || img->w == 0 || img->h == 0 || sw <= 0 || sh <= 0) return;
    if (img->format > E32_FMT_PAL4) return;
    if (img->format != E32_FMT_RGB565 && !img->palette) return;
    bool fx = (flags & E32_FLIP_X) != 0, fy = (flags & E32_FLIP_Y) != 0;
    /* keep x/y within int range math */
    if (x < -65536 || x > 65536 || y < -65536 || y > 65536) return;
    if (!clip_axis(&sx, &sw, &x, img->w, R.cx0, R.cx1, fx)) return;
    if (!clip_axis(&sy, &sh, &y, img->h, R.cy0, R.cy1, fy)) return;

    if (!R.have_img || R.img.pixels != img->pixels || R.img.palette != img->palette ||
        R.img.w != img->w || R.img.ih != img->h || R.img.format != img->format ||
        R.img.transparent != img->transparent) {
        cmd_image *m = (cmd_image *)alloc_cmd(sizeof *m, OP_IMAGE, RR_STATE_Y0, RR_STATE_Y1);
        if (!m) return;
        m->pixels = img->pixels;
        m->palette = img->palette;
        m->transparent = img->transparent;
        m->w = img->w;
        m->ih = img->h;
        m->format = img->format;
        m->pad[0] = m->pad[1] = m->pad[2] = 0;
        R.img = *m;
        R.have_img = true;
    }
    cmd_blit *k = (cmd_blit *)alloc_cmd(sizeof *k, OP_BLIT, y, y + sh - 1);
    if (!k) return;
    k->h.flags = (uint8_t)(flags & 3u);
    k->x = (int16_t)x;
    k->y = (int16_t)y;
    k->sx = (int16_t)sx;
    k->sy = (int16_t)sy;
    k->sw = (int16_t)sw;
    k->sh = (int16_t)sh;
}

void rr_tilemap(const e32_tilemap *map, int x, int y, int scroll_x, int scroll_y) {
    if (!map || !map->tileset || !map->tiles || map->tile_w == 0 || map->tile_h == 0) return;
    const e32_image *ts = map->tileset;
    int per_row = ts->w / map->tile_w;
    if (per_row <= 0) return;
    int tw = map->tile_w, th = map->tile_h;
    /* The map is drawn so that map pixel (scroll_x, scroll_y) lands on (x, y), filling the clip. */
    long long ox = (long long)x - scroll_x, oy = (long long)y - scroll_y; /* screen pos of map (0,0) */
    long long vx0 = R.cx0 - ox, vx1 = R.cx1 - ox, vy0 = R.cy0 - oy, vy1 = R.cy1 - oy; /* map px */
    if (vx1 <= 0 || vy1 <= 0) return;
    long long tx0 = vx0 < 0 ? 0 : vx0 / tw, ty0 = vy0 < 0 ? 0 : vy0 / th;
    long long tx1 = (vx1 + tw - 1) / tw, ty1 = (vy1 + th - 1) / th;
    if (tx1 > map->map_w) tx1 = map->map_w;
    if (ty1 > map->map_h) ty1 = map->map_h;
    for (long long ty = ty0; ty < ty1; ty++) {
        for (long long tx = tx0; tx < tx1; tx++) {
            uint16_t t = map->tiles[ty * map->map_w + tx];
            if (t == E32_TILE_EMPTY) continue;
            int sx = (t % per_row) * tw, sy = (t / per_row) * th;
            if (sy + th > ts->h) continue;
            rr_blit_region(ts, sx, sy, tw, th, (int)(ox + tx * tw), (int)(oy + ty * th), 0);
            if (R.overflow) return;
        }
    }
}

void rr_set_clip(int x, int y, int w, int h) {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (w > 0 && h > 0) {
        long long a = x, b = y, c = (long long)x + w, d = (long long)y + h;
        x0 = (int)(a < 0 ? 0 : (a > R.cfg.w ? R.cfg.w : a));
        y0 = (int)(b < 0 ? 0 : (b > R.cfg.h ? R.cfg.h : b));
        x1 = (int)(c < 0 ? 0 : (c > R.cfg.w ? R.cfg.w : c));
        y1 = (int)(d < 0 ? 0 : (d > R.cfg.h ? R.cfg.h : d));
    }
    if (x1 <= x0 || y1 <= y0) x0 = y0 = x1 = y1 = 0;
    if (x0 == R.cx0 && y0 == R.cy0 && x1 == R.cx1 && y1 == R.cy1) return;
    cmd_clip *k = (cmd_clip *)alloc_cmd(sizeof *k, OP_CLIP, RR_STATE_Y0, RR_STATE_Y1);
    if (!k) return;
    k->x0 = (int16_t)x0;
    k->y0 = (int16_t)y0;
    k->x1 = (int16_t)x1;
    k->y1 = (int16_t)y1;
    R.cx0 = x0; R.cy0 = y0; R.cx1 = x1; R.cy1 = y1;
}

void rr_reset_clip(void) { rr_set_clip(0, 0, R.cfg.w, R.cfg.h); }

/* ---------------------------------------------------------------------------------------- */
/* Replay                                                                                  */

typedef struct {
    uint16_t *buf;  /* band buffer, row 0 = screen row by0 */
    int w;          /* screen width = band stride */
    int by0;
    int ex0, ey0, ex1, ey1; /* effective clip: current clip & band rows, exclusive */
} band_ctx;

static inline void span(const band_ctx *b, int y, int x0, int x1, e32_color c) { /* inclusive */
    if (y < b->ey0 || y >= b->ey1) return;
    if (x0 < b->ex0) x0 = b->ex0;
    if (x1 >= b->ex1) x1 = b->ex1 - 1;
    if (x0 > x1) return;
    uint16_t *p = b->buf + (size_t)(y - b->by0) * b->w + x0;
    for (int i = x0; i <= x1; i++) *p++ = c;
}

static inline void plot(const band_ctx *b, int x, int y, e32_color c) {
    if (x < b->ex0 || x >= b->ex1 || y < b->ey0 || y >= b->ey1) return;
    b->buf[(size_t)(y - b->by0) * b->w + x] = c;
}

static uint32_t isqrt32(uint32_t v) {
    uint32_t r = 0, bit = 1u << 30;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

/* Half width of circle row dy: the largest x with x^2 + dy^2 <= r^2 + r; -1 if none. */
static int circle_hw(int r, int dy) {
    if (dy < 0) dy = -dy;
    if (dy > r) return -1;
    uint32_t v = (uint32_t)r * (uint32_t)r + (uint32_t)r - (uint32_t)dy * (uint32_t)dy;
    return (int)isqrt32(v);
}

static void draw_line(const band_ctx *b, int x0, int y0, int x1, int y1, e32_color c) {
    /* Bresenham, endpoints included. Walk only as long as needed for this band. */
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        plot(b, x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        /* past the band in the walking direction: nothing more to plot */
        if ((sy > 0 && y0 >= b->ey1) || (sy < 0 && y0 < b->ey0)) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void draw_text(const band_ctx *b, const cmd_text *k) {
    const char *s = (const char *)(k + 1);
    const int sc = k->scale, cw = E32_FONT_W * sc, ch = E32_FONT_H * sc;
    int line_y = k->y, cx = k->x;
    for (int i = 0; i < k->len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\n') { line_y += ch; cx = k->x; continue; }
        if (line_y >= b->ey1) break;
        if (line_y + ch <= b->ey0 || cx >= b->ex1 || cx + cw <= b->ex0) { cx += cw; continue; }
        if (c < E32_FONT_FIRST || c > E32_FONT_LAST) c = '?';
        const uint8_t *g = &e32_font5x7[(c - E32_FONT_FIRST) * 5];
        int ya = imax(line_y, b->ey0), yb = imin(line_y + ch, b->ey1);
        for (int y = ya; y < yb; y++) {
            int row = (y - line_y) / sc;
            for (int col = 0; col < E32_FONT_W; col++) {
                bool on = col < 5 && ((g[col] >> row) & 1);
                if (on) span(b, y, cx + col * sc, cx + col * sc + sc - 1, k->fg);
                else if (k->has_bg) span(b, y, cx + col * sc, cx + col * sc + sc - 1, k->bg);
            }
        }
        cx += cw;
    }
}

static void draw_blit(const band_ctx *b, const cmd_image *im, const cmd_blit *k) {
    bool fx = k->h.flags & E32_FLIP_X, fy = k->h.flags & E32_FLIP_Y;
    int ya = imax(k->y, b->ey0), yb = imin(k->y + k->sh, b->ey1);
    int xa = imax(k->x, b->ex0), xb = imin(k->x + k->sw, b->ex1);
    if (ya >= yb || xa >= xb) return;
    const int32_t tr = im->transparent;
    for (int y = ya; y < yb; y++) {
        int i = y - k->y;
        int srow = fy ? k->sy + k->sh - 1 - i : k->sy + i;
        uint16_t *dst = b->buf + (size_t)(y - b->by0) * b->w;
        for (int x = xa; x < xb; x++) {
            int j = x - k->x;
            int scol = fx ? k->sx + k->sw - 1 - j : k->sx + j;
            e32_color c;
            switch (im->format) {
            case E32_FMT_RGB565:
                c = ((const uint16_t *)im->pixels)[(size_t)srow * im->w + scol];
                if ((int32_t)c == tr) continue;
                break;
            case E32_FMT_PAL8: {
                uint8_t idx = ((const uint8_t *)im->pixels)[(size_t)srow * im->w + scol];
                if ((int32_t)idx == tr) continue;
                c = im->palette[idx];
                break;
            }
            default: { /* PAL4 */
                const uint8_t *row = (const uint8_t *)im->pixels + (size_t)srow * ((im->w + 1u) / 2u);
                uint8_t v = row[scol >> 1];
                uint8_t idx = (scol & 1) ? (v & 0x0F) : (v >> 4);
                if ((int32_t)idx == tr) continue;
                c = im->palette[idx];
                break;
            }
            }
            dst[x] = c;
        }
    }
}

static void replay_band(int by0, int by1) {
    band_ctx b;
    b.buf = R.cfg.band;
    b.w = R.cfg.w;
    b.by0 = by0;
    int cx0 = 0, cy0 = 0, cx1 = R.cfg.w, cy1 = R.cfg.h;
    const cmd_image *img = 0;
    b.ex0 = cx0; b.ex1 = cx1; b.ey0 = imax(cy0, by0); b.ey1 = imin(cy1, by1);

    const uint8_t *p = R.cfg.arena, *end = R.cfg.arena + R.used;
    while (p < end) {
        const rr_hdr *h = (const rr_hdr *)p;
        p += h->size;
        if (h->op == OP_CLIP) {
            const cmd_clip *k = (const cmd_clip *)h;
            cx0 = k->x0; cy0 = k->y0; cx1 = k->x1; cy1 = k->y1;
            b.ex0 = cx0; b.ex1 = cx1; b.ey0 = imax(cy0, by0); b.ey1 = imin(cy1, by1);
            continue;
        }
        if (h->op == OP_IMAGE) { img = (const cmd_image *)h; continue; }
        if (h->y1 < by0 || h->y0 >= by1) continue;
        if (b.ey0 >= b.ey1 || b.ex0 >= b.ex1) continue;
        switch (h->op) {
        case OP_PIXEL: { const cmd_pixel *k = (const cmd_pixel *)h; plot(&b, k->x, h->y0, k->c); break; }
        case OP_FILL: {
            const cmd_fill *k = (const cmd_fill *)h;
            int ya = imax(h->y0, b.ey0), yb = imin(h->y1 + 1, b.ey1);
            for (int y = ya; y < yb; y++) span(&b, y, k->x0, k->x1, k->c);
            break;
        }
        case OP_RECT: {
            const cmd_geom *k = (const cmd_geom *)h;
            span(&b, k->y0, k->x0, k->x1, k->c);
            span(&b, k->y1, k->x0, k->x1, k->c);
            int ya = imax(k->y0 + 1, b.ey0), yb = imin(k->y1, b.ey1);
            for (int y = ya; y < yb; y++) { plot(&b, k->x0, y, k->c); plot(&b, k->x1, y, k->c); }
            break;
        }
        case OP_LINE: {
            const cmd_geom *k = (const cmd_geom *)h;
            draw_line(&b, k->x0, k->y0, k->x1, k->y1, k->c);
            break;
        }
        case OP_FCIRCLE:
        case OP_CIRCLE: {
            const cmd_circle *k = (const cmd_circle *)h;
            int ya = imax(k->cy - k->r, b.ey0), yb = imin(k->cy + k->r + 1, b.ey1);
            for (int y = ya; y < yb; y++) {
                int dy = y - k->cy;
                int outer = circle_hw(k->r, dy);
                if (h->op == OP_FCIRCLE) { span(&b, y, k->cx - outer, k->cx + outer, k->c); continue; }
                int ady = dy < 0 ? -dy : dy;
                int inner = circle_hw(k->r, ady + 1);
                if (inner >= outer) inner = outer - 1;
                span(&b, y, k->cx - outer, k->cx - inner - 1, k->c);
                span(&b, y, k->cx + inner + 1, k->cx + outer, k->c);
            }
            break;
        }
        case OP_TEXT: draw_text(&b, (const cmd_text *)h); break;
        case OP_BLIT: if (img) draw_blit(&b, img, (const cmd_blit *)h); break;
        default: break;
        }
    }
}

/* FNV-1a 64 over the commands that affect a band. */
static uint64_t band_hash(int by0, int by1) {
    uint64_t hsh = 0xcbf29ce484222325ull;
    const uint64_t P = 0x100000001b3ull;
    hsh = (hsh ^ R.bg) * P;
    hsh = (hsh ^ (uint64_t)by0) * P;
    const uint8_t *p = R.cfg.arena, *end = R.cfg.arena + R.used;
    while (p < end) {
        const rr_hdr *h = (const rr_hdr *)p;
        const uint8_t *q = p;
        p += h->size;
        if (h->op != OP_CLIP && h->op != OP_IMAGE && (h->y1 < by0 || h->y0 >= by1)) continue;
        while (q < p) hsh = (hsh ^ *q++) * P;
    }
    return hsh;
}

void rr_present(rr_send_fn send, void *ctx, rr_stats *st) {
    const int w = R.cfg.w, bh = R.cfg.band_h;
    const bool force = R.force || R.invalidate || !R.cfg.skip_unchanged || !R.cfg.band_hash;
    uint32_t sent = 0, rows_sent = 0;
    for (int bi = 0; bi < R.nbands; bi++) {
        int by0 = bi * bh, by1 = imin(by0 + bh, R.cfg.h);
        if (R.cfg.skip_unchanged && R.cfg.band_hash) {
            uint64_t hv = band_hash(by0, by1);
            bool same = R.cfg.band_hash[bi] == hv;
            R.cfg.band_hash[bi] = hv;
            if (same && !force) continue;
        }
        if (R.cfg.band2) { /* alternate buffers so the previous band can still be in flight */
            uint16_t *t = R.cfg.band; R.cfg.band = R.cfg.band2; R.cfg.band2 = t;
        }
        uint16_t *px = R.cfg.band;
        size_t n = (size_t)(by1 - by0) * w;
        for (size_t i = 0; i < n; i++) px[i] = R.bg;
        replay_band(by0, by1);
        if (send) send(by0, by1 - by0, px, ctx);
        sent++;
        rows_sent += (uint32_t)(by1 - by0);
    }
    if (st) {
        st->list_bytes = R.used;
        st->commands = R.commands;
        st->dropped = R.dropped;
        st->bands_sent = sent;
        st->bands_total = (uint32_t)R.nbands;
        st->bytes_sent = rows_sent * (uint32_t)w * 2u;
    }
    R.force = false;
    reset_frame();
}
