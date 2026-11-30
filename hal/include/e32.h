/*
 * e32.h - the esp32_dev HAL contract (API version 1).
 *
 * Every app is written against this header only. The same source builds:
 *   - for the browser emulator: Emscripten -> app.wasm, linked to hal/wasm
 *   - for the board: arduino-cli, linked to hal/esp32 (TFT_eSPI + DMA, XPT2046, Bluepad32, SD)
 *   - for Linux boards (Arduino UNO Q): the native compiler, linked to hal/linux (SDL2)
 *
 * CHANGES TO THIS FILE GO THROUGH THE LEAD AGENT ONLY. Backends must implement every function
 * declared here; behaviour that differs between targets is called out explicitly.
 *
 * Conventions
 *   - Pure C API (usable from C and C++). No allocation is required to call it.
 *   - Coordinates are logical screen pixels after the board's rotation; (0,0) is top-left,
 *     x grows right, y grows down. Everything is clipped to the screen and the current clip.
 *   - Colours are RGB565 (e32_color). Backends handle byte order for the panel.
 *   - Not thread-safe: call it only from app_init / app_frame (the HAL's own task).
 */
#ifndef E32_H
#define E32_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define E32_API_VERSION 1

/* printf-style format checking where the compiler supports it. */
#if defined(__GNUC__) || defined(__clang__)
#define E32_PRINTF(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define E32_PRINTF(fmt_idx, arg_idx)
#endif

/* ========================================================================================
 * Lifecycle: implemented BY THE APP, called by the HAL.
 * ======================================================================================== */

/* Called once after the HAL is ready (display cleared to black, input and storage up). */
void app_init(void);

/* Called once per frame, at up to the target rate (default 60 Hz, see e32_set_target_fps).
 * dt_ms is the time since the previous call (0 on the first call). All e32_draw_* calls made
 * during app_frame build that frame; the HAL presents the frame when app_frame returns. */
void app_frame(uint32_t dt_ms);

/* ========================================================================================
 * Board info
 * ======================================================================================== */

typedef enum {
    E32_CAP_TOUCH       = 1u << 0, /* touch panel (e32_touch)                               */
    E32_CAP_PAD         = 1u << 1, /* Bluetooth / USB / browser gamepad input               */
    E32_CAP_BUTTONS     = 1u << 2, /* physical buttons on the board                         */
    E32_CAP_AUDIO       = 1u << 3, /* tone + sample output                                  */
    E32_CAP_STORAGE     = 1u << 4, /* e32_file_* backed by SD (board) or IndexedDB (browser) */
    E32_CAP_PSRAM       = 1u << 5, /* external PSRAM (big heap, full framebuffer possible)  */
    E32_CAP_FRAMEBUFFER = 1u << 6  /* the backend renders into a full framebuffer           */
} e32_cap;

typedef enum {
    E32_TARGET_WASM  = 1,
    E32_TARGET_ESP32 = 2,
    E32_TARGET_LINUX = 3   /* native Linux build (hal/linux, SDL2), e.g. the Arduino UNO Q */
} e32_target_kind;

int         e32_screen_w(void);       /* logical width, e.g. 480 on the FNK0114S  */
int         e32_screen_h(void);       /* logical height, e.g. 320 on the FNK0114S */
const char *e32_board_name(void);     /* profile "name", e.g. "Freenove FNK0114S" */
const char *e32_board_id(void);       /* profile "id", e.g. "fnk0114s"           */
bool        e32_has(uint32_t caps);   /* true when ALL bits in caps are present   */
int         e32_target(void);         /* an e32_target_kind                       */

/* Bytes of heap still available to the app. On the board this is the real free heap; in the
 * emulator it is the profile's free_heap_bytes minus what the app has malloc'd (the emulator
 * warns in the console when an allocation pushes past the budget). */
uint32_t    e32_free_heap(void);

/* ========================================================================================
 * Colours
 * ======================================================================================== */

typedef uint16_t e32_color; /* RGB565: rrrrrggg gggbbbbb */

#define E32_RGB(r, g, b) \
    ((e32_color)((((uint32_t)(r) & 0xF8u) << 8) | (((uint32_t)(g) & 0xFCu) << 3) | (((uint32_t)(b) & 0xF8u) >> 3)))

#define E32_BLACK   ((e32_color)0x0000)
#define E32_WHITE   ((e32_color)0xFFFF)
#define E32_RED     ((e32_color)0xF800)
#define E32_GREEN   ((e32_color)0x07E0)
#define E32_BLUE    ((e32_color)0x001F)
#define E32_YELLOW  ((e32_color)0xFFE0)
#define E32_CYAN    ((e32_color)0x07FF)
#define E32_MAGENTA ((e32_color)0xF81F)
#define E32_ORANGE  ((e32_color)0xFD20)
#define E32_GRAY    ((e32_color)0x8410)
#define E32_DARKGRAY ((e32_color)0x4208)

/* Pass as the background of e32_draw_text to draw glyphs only (transparent background). */
#define E32_NO_BG   0x10000u

/* ========================================================================================
 * Drawing (immediate mode, strip rendered)
 *
 * Frame model: FULL REDRAW. Each frame starts from the background colour (e32_clear; black
 * until first set) and shows exactly what that frame's draw calls produce, in call order
 * (later calls draw over earlier ones). Nothing carries over from the previous frame.
 *
 * Implementation note (both backends): draw calls are recorded into a per-frame draw list.
 * After app_frame returns, the HAL renders the list band by band (profile hal.band_height
 * rows, e.g. 480x16) into a small buffer and sends each band to the panel (DMA on the board,
 * double buffered). This keeps a 480x320 frame within a no-PSRAM heap. A backend MAY skip
 * sending a band whose commands are identical to the previous frame's; therefore image pixel
 * data passed to e32_blit* must not change while referenced, unless e32_invalidate() is called.
 *
 * The draw list has a fixed size (profile hal.draw_list_bytes). Text is copied into it, so
 * the string passed to e32_draw_text may be a temporary buffer. On overflow the remaining
 * commands of the frame are dropped and a warning is logged once per frame.
 * ======================================================================================== */

/* Set the frame's background colour (what every band starts from). May be called anywhere
 * in app_frame; the last call of the frame wins. It persists to later frames. */
void e32_clear(e32_color bg);

void e32_draw_pixel(int x, int y, e32_color c);
void e32_fill_rect(int x, int y, int w, int h, e32_color c);
void e32_draw_rect(int x, int y, int w, int h, e32_color c);         /* 1 px outline */
void e32_draw_line(int x0, int y0, int x1, int y1, e32_color c);     /* 1 px, endpoints included */
void e32_fill_circle(int cx, int cy, int r, e32_color c);
void e32_draw_circle(int cx, int cy, int r, e32_color c);            /* 1 px outline */

/* Built-in font: one fixed 6x8 cell font (5x7 glyphs, printable ASCII 0x20-0x7E, others
 * drawn as '?'). scale 1..8 multiplies the cell (scale 2 -> 12x16 cells). '\n' starts a new
 * line at the original x. bg is an e32_color, or E32_NO_BG for a transparent background.
 * Both backends use the same glyph bitmap, so text is pixel identical. */
void e32_draw_text(int x, int y, const char *text, e32_color fg, uint32_t bg, int scale);
int  e32_text_width(const char *text, int scale);  /* pixels, longest line */
#define E32_FONT_W 6
#define E32_FONT_H 8

/* Images */
typedef enum {
    E32_FMT_RGB565 = 0, /* pixels: const uint16_t[w*h], row major                          */
    E32_FMT_PAL8   = 1, /* pixels: const uint8_t[w*h] palette indices                      */
    E32_FMT_PAL4   = 2  /* pixels: 2 px per byte, high nibble = left pixel; each row starts
                           on a byte boundary (row stride = (w+1)/2 bytes)                  */
} e32_format;

#define E32_NO_TRANSPARENT (-1)

typedef struct {
    uint16_t         w, h;
    uint8_t          format;      /* e32_format */
    uint8_t          reserved;    /* must be 0  */
    const void      *pixels;
    const e32_color *palette;     /* PAL8: up to 256 entries, PAL4: 16; NULL for RGB565 */
    /* Transparency: for PAL formats a palette INDEX that is not drawn; for RGB565 a colour
     * key that is not drawn. E32_NO_TRANSPARENT (-1) draws every pixel. */
    int32_t          transparent;
} e32_image;

typedef enum {
    E32_FLIP_NONE = 0,
    E32_FLIP_X    = 1u << 0,
    E32_FLIP_Y    = 1u << 1
} e32_blit_flags;

/* Draw a whole image with its top-left at (x, y). */
void e32_blit(const e32_image *img, int x, int y, uint32_t flags);
/* Draw the sub-rectangle (sx, sy, sw, sh) of img (e.g. one frame of a sprite sheet). */
void e32_blit_region(const e32_image *img, int sx, int sy, int sw, int sh, int x, int y, uint32_t flags);

/* Clip all following draw calls of this frame to a rectangle (intersected with the screen).
 * The clip resets to the full screen at the start of every frame. */
void e32_set_clip(int x, int y, int w, int h);
void e32_reset_clip(void);

/* Tell the backend that image pixel data changed (disables band skipping for one frame). */
void e32_invalidate(void);

/* ---- Tiles (optional helper layer built on the same draw list) ---- */

#define E32_TILE_EMPTY 0xFFFFu

typedef struct {
    const e32_image *tileset;   /* tiles laid out left to right, top to bottom          */
    uint16_t         tile_w, tile_h;
    uint16_t         map_w, map_h;   /* in tiles                                         */
    const uint16_t  *tiles;     /* map_w*map_h tile indices, E32_TILE_EMPTY = not drawn */
} e32_tilemap;

/* Draw the map so that map pixel (scroll_x, scroll_y) lands on screen pixel (x, y), filling
 * the clip rectangle (or the screen). The map does not wrap; outside it nothing is drawn.
 * The tileset's transparency applies. Cost is one command per visible tile. */
void e32_draw_tilemap(const e32_tilemap *map, int x, int y, int scroll_x, int scroll_y);

/* ========================================================================================
 * Input
 * ======================================================================================== */

typedef enum {
    E32_BTN_UP     = 1u << 0,
    E32_BTN_DOWN   = 1u << 1,
    E32_BTN_LEFT   = 1u << 2,
    E32_BTN_RIGHT  = 1u << 3,
    E32_BTN_A      = 1u << 4,
    E32_BTN_B      = 1u << 5,
    E32_BTN_X      = 1u << 6,
    E32_BTN_Y      = 1u << 7,
    E32_BTN_L      = 1u << 8,
    E32_BTN_R      = 1u << 9,
    E32_BTN_START  = 1u << 10,
    E32_BTN_SELECT = 1u << 11,
    E32_BTN_MENU   = 1u << 12   /* HOME on a pad, board BOOT button, Escape in the browser */
} e32_button;

/* Buttons held now: OR of every source (Bluetooth pads, board buttons; in the browser the
 * keyboard and Gamepad API). Sampled once per frame, before app_frame. A pad's d-pad and
 * left stick both set UP/DOWN/LEFT/RIGHT. */
uint32_t e32_buttons(void);
/* Buttons that went from released to held since the previous frame. */
uint32_t e32_buttons_pressed(void);

typedef enum { E32_AXIS_LX = 0, E32_AXIS_LY = 1, E32_AXIS_RX = 2, E32_AXIS_RY = 3 } e32_axis_id;
/* Analog stick, -512..511 (0 = centre, negative = left/up). 0 when no analog source. */
int e32_axis(int axis);

/* Touch (or the mouse in the browser): true while pressed, with *x, *y in screen pixels.
 * x or y may be NULL. Returns false (and leaves *x, *y unchanged) when not pressed or when
 * the board has no touch panel. Sampled once per frame, before app_frame. */
bool e32_touch(int *x, int *y);

/* ========================================================================================
 * Time and randomness
 * ======================================================================================== */

uint32_t e32_millis(void);              /* ms since start; wraps after ~49 days */
uint32_t e32_micros(void);              /* us since start; wraps after ~71 min  */
/* Frame rate cap, 1..60 (default 60). The real rate may be lower (see the profile's SPI
 * speed: a full 480x320 RGB565 frame at 80 MHz takes ~31 ms to send). */
void     e32_set_target_fps(int fps);
uint32_t e32_random(void);              /* 32 random bits (xorshift; seeded from hardware) */
void     e32_random_seed(uint32_t seed); /* make e32_random deterministic                 */

/* ========================================================================================
 * Storage: small per-app files (save games, settings)
 *
 * Board: SD card under /e32/<app>/<name>. Browser: IndexedDB, namespaced per app.
 * name: 1-32 chars of [A-Za-z0-9_.-], no directories. Writes replace the whole file.
 * Reads/writes are synchronous (the browser keeps an in-memory mirror and persists it).
 * ======================================================================================== */

#define E32_FILE_NAME_MAX 32

/* Returns bytes read (<= max), or -1 if missing / error. */
int32_t e32_file_read(const char *name, void *buf, uint32_t max);
/* Returns len on success, -1 on error (no SD card, bad name, full). */
int32_t e32_file_write(const char *name, const void *data, uint32_t len);
/* Size in bytes, or -1 if missing. */
int32_t e32_file_size(const char *name);
bool    e32_file_remove(const char *name);

/* ========================================================================================
 * Audio: one square-wave tone channel + one 8-bit sample channel, mixed.
 * No-ops (but safe) when the board has no audio.
 * ======================================================================================== */

/* Square wave at freq_hz for ms milliseconds (ms 0 = until e32_tone_stop). Replaces any
 * tone already playing. Does not block. */
void e32_tone(uint32_t freq_hz, uint32_t ms);
void e32_tone_stop(void);
/* Play unsigned 8-bit mono PCM (128 = silence) at rate_hz (4000..22050). The data must stay
 * valid until playback ends. Replaces any sample already playing. Does not block. */
void e32_play_samples(const uint8_t *pcm, uint32_t len, uint32_t rate_hz);
bool e32_audio_busy(void);              /* tone or sample still playing */
void e32_set_volume(uint8_t volume);    /* 0..255, default 128          */

/* ========================================================================================
 * Log: printf-style, one line per call (a trailing '\n' is added if missing).
 * Board: Serial at 115200. Browser: the IDE console. Lines are truncated at 255 chars.
 * ======================================================================================== */

void e32_log(const char *fmt, ...) E32_PRINTF(1, 2);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* E32_H */
