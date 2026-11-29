/*
 * e32_wasm.c - the wasm backend of e32.h (the browser emulator).
 *
 * The app and this HAL are one standalone wasm module. The JS runtime (runtime/e32-core.js)
 * provides the "e32" imports below and drives the module through the e32__* exports:
 *
 *   _initialize()                      C/C++ constructors (reactor module)
 *   e32__scratch() -> ptr              256-byte buffer JS writes strings into
 *   e32__setup(w, h, band_h, draw_list_bytes, free_heap_bytes, caps) -> 0 | -1
 *   e32__set_name(kind)                copy scratch into board name (0) / id (1)
 *   e32__set_option(id, value)         0: skip unchanged bands (default 1)
 *   e32__input(buttons, touch, tx, ty, lx, ly, rx, ry)
 *   e32__init()                        app_init + present the first frame
 *   e32__frame(dt_ms)                  app_frame + present
 *   e32__stat(id) -> u32               see enum stat_id
 *
 * The draw list + band renderer is e32_render.c (portable; the ESP32 backend can share it).
 * Bands are handed to JS through the "band" import as native-endian RGB565.
 *
 * Heap budget: malloc/free/calloc/realloc/memalign/posix_memalign/aligned_alloc are wrapped
 * (strong definitions over emscripten's weak dlmalloc aliases) and the usable size of every
 * live block is counted against the profile's free_heap_bytes. HAL buffers use
 * emscripten_builtin_malloc and are not counted (on the board they exist before app_init too).
 */
#include <emscripten/heap.h>
#include <errno.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "e32.h"
#include "e32_render.h"

#define IMPORT(name) __attribute__((import_module("e32"), import_name(#name)))
#define EXPORT(name) __attribute__((export_name(#name), used))

IMPORT(log) void js_log(const char *s, int len);
IMPORT(now_us) double js_now_us(void);
IMPORT(band) void js_band(int y, int rows, const uint16_t *pixels);
IMPORT(seed) uint32_t js_seed(void);
IMPORT(set_target_fps) void js_set_target_fps(int fps);
IMPORT(file_read) int32_t js_file_read(const char *name, int name_len, void *buf, uint32_t max);
IMPORT(file_write) int32_t js_file_write(const char *name, int name_len, const void *data, uint32_t len);
IMPORT(file_size) int32_t js_file_size(const char *name, int name_len);
IMPORT(file_remove) int32_t js_file_remove(const char *name, int name_len);
IMPORT(tone) void js_tone(uint32_t freq_hz, uint32_t ms);
IMPORT(tone_stop) void js_tone_stop(void);
IMPORT(play_samples) void js_play_samples(const uint8_t *pcm, uint32_t len, uint32_t rate_hz);
IMPORT(audio_busy) int js_audio_busy(void);
IMPORT(set_volume) void js_set_volume(int volume);

enum stat_id {
    STAT_HEAP_USED = 0,
    STAT_HEAP_PEAK,
    STAT_HEAP_LIMIT,
    STAT_LIST_BYTES,
    STAT_LIST_LIMIT,
    STAT_COMMANDS,
    STAT_DROPPED,
    STAT_BANDS_SENT,
    STAT_BANDS_TOTAL,
    STAT_BYTES_SENT,
    STAT_TARGET_FPS,
    STAT_ALLOCS,
    STAT_COUNT
};

static struct {
    int       w, h, band_h;
    uint32_t  caps;
    uint32_t  list_limit;
    char      name[64];
    char      id[40];
    bool      ready;
    /* input, sampled once per frame by e32__input */
    uint32_t  buttons, prev_buttons, pressed;
    bool      touch;
    int       tx, ty;
    int       axis[4];
    /* time */
    double    t0_us;
    int       target_fps;
    /* random */
    uint32_t  rng;
    /* last present */
    rr_stats  st;
    /* frame-in-progress guard */
    bool      in_frame;
} G = { .w = 480, .h = 320, .band_h = 16, .target_fps = 60, .rng = 0x9E3779B9u };

static char scratch[256];

/* ---------------------------------------------------------------------------------------- */
/* Heap tracking                                                                           */

static struct {
    uint32_t used, peak, limit, allocs;
    bool     over;      /* currently over the budget (warned) */
    bool     in_log;
} H = { .limit = 0xFFFFFFFFu };

static void heap_log(const char *fmt, ...) {
    if (H.in_log) return;
    H.in_log = true;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > 255) n = 255;
    js_log(buf, n);
    H.in_log = false;
}

static void heap_add(void *p, size_t req) {
    if (!p) return;
    size_t n = malloc_usable_size(p);
    H.used += (uint32_t)n;
    H.allocs++;
    if (H.used > H.peak) H.peak = H.used;
    if (H.used > H.limit && !H.over) {
        H.over = true;
        heap_log("[e32] heap budget exceeded: malloc(%u) brings the app to %u bytes, "
                 "but %s has only %u bytes of free heap. This will fail on the board.",
                 (unsigned)req, (unsigned)H.used, G.name[0] ? G.name : "the board", (unsigned)H.limit);
    }
}

static void heap_sub(void *p) {
    if (!p) return;
    size_t n = malloc_usable_size(p);
    H.used -= (uint32_t)n;
    H.allocs--;
    if (H.over && H.used <= H.limit) H.over = false; /* re-arm the warning */
}

void *malloc(size_t n) {
    void *p = emscripten_builtin_malloc(n);
    heap_add(p, n);
    return p;
}

void free(void *p) {
    heap_sub(p);
    emscripten_builtin_free(p);
}

void *calloc(size_t a, size_t b) {
    void *p = emscripten_builtin_calloc(a, b);
    heap_add(p, a * b);
    return p;
}

void *realloc(void *old, size_t n) {
    if (old && n == 0) { free(old); return 0; }
    size_t before = old ? malloc_usable_size(old) : 0;
    void *p = emscripten_builtin_realloc(old, n);
    if (!p) return p; /* old block untouched */
    if (old) { H.used -= (uint32_t)before; H.allocs--; }
    heap_add(p, n);
    return p;
}

void *memalign(size_t align, size_t n) {
    void *p = emscripten_builtin_memalign(align, n);
    heap_add(p, n);
    return p;
}

void *aligned_alloc(size_t align, size_t n) { return memalign(align, n); }

int posix_memalign(void **out, size_t align, size_t n) {
    if (align < sizeof(void *) || (align & (align - 1))) return EINVAL;
    void *p = memalign(align, n);
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}

/* ---------------------------------------------------------------------------------------- */
/* Exports driven by the JS runtime                                                        */

EXPORT(e32__scratch) char *e32__scratch(void) { return scratch; }

EXPORT(e32__setup) int e32__setup(int w, int h, int band_h, int list_bytes, uint32_t free_heap, uint32_t caps) {
    if (G.ready || w <= 0 || h <= 0 || w > 4096 || h > 4096) return -1;
    if (band_h < 1) band_h = 1;
    if (band_h > h) band_h = h;
    if (list_bytes < 1024) list_bytes = 1024;
    G.w = w;
    G.h = h;
    G.band_h = band_h;
    G.caps = caps;
    G.list_limit = (uint32_t)list_bytes;
    int nb = rr_band_count(h, band_h);
    rr_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.w = w;
    cfg.h = h;
    cfg.band_h = band_h;
    cfg.arena = (uint8_t *)emscripten_builtin_memalign(8, (size_t)list_bytes);
    cfg.arena_bytes = (uint32_t)list_bytes;
    cfg.band = (uint16_t *)emscripten_builtin_malloc((size_t)w * band_h * 2);
    cfg.band_hash = (uint64_t *)emscripten_builtin_calloc((size_t)nb, sizeof(uint64_t));
    cfg.skip_unchanged = true;
    if (!cfg.arena || !cfg.band || !cfg.band_hash) return -1;
    rr_setup(&cfg);
    H.limit = free_heap;
    G.t0_us = js_now_us();
    uint32_t s = js_seed();
    G.rng = s ? s : 0x9E3779B9u;
    G.ready = true;
    if (H.used > H.limit && !H.over) {
        H.over = true;
        heap_log("[e32] heap budget exceeded before app_init: static constructors hold %u bytes, "
                 "the board has %u", (unsigned)H.used, (unsigned)H.limit);
    }
    return 0;
}

EXPORT(e32__set_name) void e32__set_name(int kind) {
    scratch[sizeof scratch - 1] = 0;
    if (kind == 0) { strncpy(G.name, scratch, sizeof G.name - 1); G.name[sizeof G.name - 1] = 0; }
    else { strncpy(G.id, scratch, sizeof G.id - 1); G.id[sizeof G.id - 1] = 0; }
}

static bool g_skip_unchanged = true;

EXPORT(e32__set_option) void e32__set_option(int id, int value) {
    if (id == 0) {
        g_skip_unchanged = value != 0;
        if (!g_skip_unchanged) rr_force_full();
    }
}

EXPORT(e32__input) void e32__input(uint32_t buttons, int touch, int tx, int ty, int lx, int ly, int rx, int ry) {
    G.buttons = buttons & 0x1FFFu;
    G.touch = touch != 0;
    G.tx = tx;
    G.ty = ty;
    G.axis[0] = lx; G.axis[1] = ly; G.axis[2] = rx; G.axis[3] = ry;
    for (int i = 0; i < 4; i++) {
        if (G.axis[i] < -512) G.axis[i] = -512;
        if (G.axis[i] > 511) G.axis[i] = 511;
    }
}

static void send_band(int y, int rows, const uint16_t *px, void *ctx) {
    (void)ctx;
    js_band(y, rows, px);
}

static void present(void) {
    if (!g_skip_unchanged) rr_force_full();
    rr_present(send_band, 0, &G.st);
    if (G.st.dropped) {
        e32_log("[e32] draw list overflow: %u commands dropped this frame (draw_list_bytes = %u). "
                "Draw less per frame, or use bigger primitives / tilemaps.",
                (unsigned)G.st.dropped, (unsigned)G.list_limit);
    }
}

static void sample_buttons(void) {
    G.pressed = G.buttons & ~G.prev_buttons;
    G.prev_buttons = G.buttons;
}

EXPORT(e32__init) void e32__init(void) {
    if (!G.ready) return;
    sample_buttons();
    G.in_frame = true;
    app_init();
    G.in_frame = false;
    present();
}

EXPORT(e32__frame) void e32__frame(uint32_t dt_ms) {
    if (!G.ready) return;
    sample_buttons();
    G.in_frame = true;
    app_frame(dt_ms);
    G.in_frame = false;
    present();
}

EXPORT(e32__stat) uint32_t e32__stat(int id) {
    switch (id) {
    case STAT_HEAP_USED: return H.used;
    case STAT_HEAP_PEAK: return H.peak;
    case STAT_HEAP_LIMIT: return H.limit;
    case STAT_LIST_BYTES: return G.st.list_bytes;
    case STAT_LIST_LIMIT: return G.list_limit;
    case STAT_COMMANDS: return G.st.commands;
    case STAT_DROPPED: return G.st.dropped;
    case STAT_BANDS_SENT: return G.st.bands_sent;
    case STAT_BANDS_TOTAL: return G.st.bands_total;
    case STAT_BYTES_SENT: return G.st.bytes_sent;
    case STAT_TARGET_FPS: return (uint32_t)G.target_fps;
    case STAT_ALLOCS: return H.allocs;
    default: return 0;
    }
}

/* ---------------------------------------------------------------------------------------- */
/* e32.h: board info                                                                       */

int e32_screen_w(void) { return G.w; }
int e32_screen_h(void) { return G.h; }
const char *e32_board_name(void) { return G.name; }
const char *e32_board_id(void) { return G.id; }
bool e32_has(uint32_t caps) { return (G.caps & caps) == caps; }
int e32_target(void) { return E32_TARGET_WASM; }

uint32_t e32_free_heap(void) { return H.used >= H.limit ? 0 : H.limit - H.used; }

/* ---------------------------------------------------------------------------------------- */
/* e32.h: input                                                                            */

uint32_t e32_buttons(void) { return G.buttons; }
uint32_t e32_buttons_pressed(void) { return G.pressed; }
int e32_axis(int axis) { return (axis >= 0 && axis < 4) ? G.axis[axis] : 0; }

bool e32_touch(int *x, int *y) {
    if (!(G.caps & E32_CAP_TOUCH) || !G.touch) return false;
    if (x) *x = G.tx;
    if (y) *y = G.ty;
    return true;
}

/* ---------------------------------------------------------------------------------------- */
/* e32.h: time and randomness                                                              */

uint32_t e32_micros(void) { return (uint32_t)(uint64_t)(js_now_us() - G.t0_us); }
uint32_t e32_millis(void) { return (uint32_t)(uint64_t)((js_now_us() - G.t0_us) / 1000.0); }

void e32_set_target_fps(int fps) {
    if (fps < 1) fps = 1;
    if (fps > 60) fps = 60;
    G.target_fps = fps;
    js_set_target_fps(fps);
}

uint32_t e32_random(void) {
    uint32_t x = G.rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    G.rng = x;
    return x;
}

void e32_random_seed(uint32_t seed) { G.rng = seed ? seed : 0x9E3779B9u; }

/* ---------------------------------------------------------------------------------------- */
/* e32.h: storage                                                                          */

static int valid_name(const char *name) {
    if (!name) return -1;
    int n = 0, dots = 0;
    for (; name[n]; n++) {
        char c = name[n];
        if (n >= E32_FILE_NAME_MAX) return -1;
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '_' || c == '.' || c == '-';
        if (!ok) return -1;
        if (c == '.') dots++;
    }
    if (n == 0 || dots == n) return -1; /* "", ".", ".." */
    return n;
}

int32_t e32_file_read(const char *name, void *buf, uint32_t max) {
    int n = valid_name(name);
    if (n < 0 || !(G.caps & E32_CAP_STORAGE) || (!buf && max)) return -1;
    return js_file_read(name, n, buf, max);
}

int32_t e32_file_write(const char *name, const void *data, uint32_t len) {
    int n = valid_name(name);
    if (n < 0 || !(G.caps & E32_CAP_STORAGE) || (!data && len)) return -1;
    return js_file_write(name, n, data, len);
}

int32_t e32_file_size(const char *name) {
    int n = valid_name(name);
    if (n < 0 || !(G.caps & E32_CAP_STORAGE)) return -1;
    return js_file_size(name, n);
}

bool e32_file_remove(const char *name) {
    int n = valid_name(name);
    if (n < 0 || !(G.caps & E32_CAP_STORAGE)) return false;
    return js_file_remove(name, n) != 0;
}

/* ---------------------------------------------------------------------------------------- */
/* e32.h: audio                                                                            */

void e32_tone(uint32_t freq_hz, uint32_t ms) {
    if (G.caps & E32_CAP_AUDIO) js_tone(freq_hz, ms);
}
void e32_tone_stop(void) {
    if (G.caps & E32_CAP_AUDIO) js_tone_stop();
}
void e32_play_samples(const uint8_t *pcm, uint32_t len, uint32_t rate_hz) {
    if (!(G.caps & E32_CAP_AUDIO) || !pcm || !len) return;
    if (rate_hz < 4000) rate_hz = 4000;
    if (rate_hz > 22050) rate_hz = 22050;
    js_play_samples(pcm, len, rate_hz);
}
bool e32_audio_busy(void) { return (G.caps & E32_CAP_AUDIO) ? js_audio_busy() != 0 : false; }
void e32_set_volume(uint8_t volume) {
    if (G.caps & E32_CAP_AUDIO) js_set_volume(volume);
}

/* ---------------------------------------------------------------------------------------- */
/* e32.h: log                                                                              */

void e32_log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt ? fmt : "(null)", ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > 255) n = 255;
    while (n > 0 && buf[n - 1] == '\n') n--; /* the line break is implied */
    js_log(buf, n);
}
