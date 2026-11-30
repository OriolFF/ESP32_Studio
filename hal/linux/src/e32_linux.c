/*
 * e32_linux.c - the Linux backend of e32.h (Arduino UNO Q and other Linux boards), on SDL2.
 *
 * The app and this HAL build into one native executable (hal/linux/build_app.mjs). main() is
 * here: it opens a window (full screen by default) and runs app_init / app_frame at the target
 * rate. Frames are drawn by the shared draw list + band renderer (hal/common/e32_render.c) into
 * a W x H RGB565 framebuffer, which SDL scales up by a whole number (nearest neighbour,
 * letterboxed) to the monitor, so pixels look the same as in the emulator.
 *
 * Board settings come from e32_board.h, generated from the profile (hal/linux/board_config.mjs).
 *
 * Input: keyboard (same keys as the browser emulator), SDL game controllers (USB or Bluetooth
 * pads paired in Linux), and the mouse or a touch screen as e32_touch.
 * Audio: SDL audio, a square-wave tone channel + an 8-bit sample channel, mixed.
 * Storage: $E32_DATA_DIR, else $XDG_DATA_HOME/e32, else ~/.local/share/e32; files go in <dir>/<app>/.
 * Log: one line per call on stdout.
 *
 * Environment:
 *   E32_WINDOWED=1        open a window instead of going full screen (F11 toggles)
 *   E32_SCALE=<n>         window scale when windowed (default: the largest that fits)
 *   E32_HEADLESS=1        no window and no audio (tests); frames still render to the framebuffer
 *   E32_FRAMES=<n>        exit after n frames (tests)
 *   E32_SCREENSHOT=<file> write the last frame as a binary PPM on exit (tests)
 *   E32_FPS_LOG=1         log fps / render time every 5 s
 *   E32_DATA_DIR=<dir>    where e32_file_* keeps files
 *
 * Quit: close the window, Ctrl+Q, or SIGINT / SIGTERM (Escape is the MENU button, like the browser).
 */
#define _GNU_SOURCE
#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "e32.h"
#include "e32_board.h"
#include "e32_render.h"

#define W E32_SCREEN_W
#define H E32_SCREEN_H

static struct {
    /* video */
    SDL_Window   *win;
    SDL_Renderer *ren;
    SDL_Texture  *tex;
    bool          headless, fullscreen;
    uint16_t     *fb;              /* W*H RGB565, what the screen shows */
    bool          fb_dirty;
    /* input, sampled once per frame */
    uint32_t      keys, pad_buttons, buttons, prev_buttons, pressed;
    int           axis[4];
    bool          touch;
    int           tx, ty;
    /* time */
    uint64_t      t0, freq;
    int           target_fps;
    /* random */
    uint32_t      rng;
    /* frame */
    rr_stats      st;
    bool          quit;
    char          data_dir[PATH_MAX];
} G = { .target_fps = 60, .rng = 0x9E3779B9u };

/* ---------------------------------------------------------------------------------------- */
/* Log                                                                                     */

void e32_log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt ? fmt : "(null)", ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > 255) n = 255;
    while (n > 0 && buf[n - 1] == '\n') n--;
    buf[n] = 0;
    fputs(buf, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

/* ---------------------------------------------------------------------------------------- */
/* Board info                                                                              */

int e32_screen_w(void) { return W; }
int e32_screen_h(void) { return H; }
const char *e32_board_name(void) { return E32_BOARD_NAME; }
const char *e32_board_id(void) { return E32_BOARD_ID; }
bool e32_has(uint32_t caps) { return ((uint32_t)E32_CAPS & caps) == caps; }
int e32_target(void) { return E32_TARGET_LINUX; }

uint32_t e32_free_heap(void) {
    /* The profile's budget, or less when the system has less memory available right now. */
    uint64_t avail = (uint64_t)E32_FREE_HEAP_BUDGET;
#ifdef __linux__
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        unsigned long long kb;
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) {
                if (kb * 1024ull < avail) avail = kb * 1024ull;
                break;
            }
        }
        fclose(f);
    }
#endif
    return avail > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)avail;
}

/* ---------------------------------------------------------------------------------------- */
/* Time and randomness                                                                     */

static uint64_t now_us(void) {
    return (SDL_GetPerformanceCounter() - G.t0) * 1000000ull / G.freq;
}
uint32_t e32_micros(void) { return (uint32_t)now_us(); }
uint32_t e32_millis(void) { return (uint32_t)(now_us() / 1000ull); }

void e32_set_target_fps(int fps) {
    if (fps < 1) fps = 1;
    if (fps > 60) fps = 60;
    G.target_fps = fps;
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

static uint32_t hw_seed(void) {
    uint32_t s = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        if (read(fd, &s, sizeof s) != (ssize_t)sizeof s) s = 0;
        close(fd);
    }
    if (!s) s = (uint32_t)SDL_GetPerformanceCounter() ^ (uint32_t)getpid() * 2654435761u;
    return s ? s : 0x9E3779B9u;
}

/* ---------------------------------------------------------------------------------------- */
/* Storage                                                                                 */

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

static int mkdirs(const char *dir) {
    char tmp[PATH_MAX];
    size_t n = strlen(dir);
    if (n == 0 || n >= sizeof tmp) return -1;
    memcpy(tmp, dir, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    return (mkdir(tmp, 0755) == 0 || errno == EEXIST) ? 0 : -1;
}

static void storage_init(void) {
    const char *d = getenv("E32_DATA_DIR");
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    int n;
    if (d && *d) n = snprintf(G.data_dir, sizeof G.data_dir, "%s/%s", d, E32_APP_NAME);
    else if (xdg && *xdg) n = snprintf(G.data_dir, sizeof G.data_dir, "%s/e32/%s", xdg, E32_APP_NAME);
    else n = snprintf(G.data_dir, sizeof G.data_dir, "%s/.local/share/e32/%s", home ? home : ".", E32_APP_NAME);
    if (n < 0 || n >= (int)sizeof G.data_dir) G.data_dir[0] = 0;
}

static bool file_path(const char *name, char *out, size_t cap) {
    if (valid_name(name) < 0 || !(E32_CAPS & E32_CAP_STORAGE) || !G.data_dir[0]) return false;
    int n = snprintf(out, cap, "%s/%s", G.data_dir, name);
    return n > 0 && n < (int)cap;
}

int32_t e32_file_read(const char *name, void *buf, uint32_t max) {
    char p[PATH_MAX];
    if (!file_path(name, p, sizeof p) || (!buf && max)) return -1;
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    size_t got = max ? fread(buf, 1, max, f) : 0;
    bool err = ferror(f);
    fclose(f);
    return err ? -1 : (int32_t)got;
}

int32_t e32_file_write(const char *name, const void *data, uint32_t len) {
    char p[PATH_MAX], tmp[PATH_MAX + 8];
    if (!file_path(name, p, sizeof p) || (!data && len) || len > 0x7FFFFFFFu) return -1;
    if (mkdirs(G.data_dir) != 0) return -1;
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    bool ok = (len == 0 || fwrite(data, 1, len, f) == len);
    ok = (fflush(f) == 0) && ok;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, p) != 0) { unlink(tmp); return -1; } /* writes replace the whole file */
    return (int32_t)len;
}

int32_t e32_file_size(const char *name) {
    char p[PATH_MAX];
    struct stat st;
    if (!file_path(name, p, sizeof p) || stat(p, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    return st.st_size > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)st.st_size;
}

bool e32_file_remove(const char *name) {
    char p[PATH_MAX];
    return file_path(name, p, sizeof p) && unlink(p) == 0;
}

/* ---------------------------------------------------------------------------------------- */
/* Audio                                                                                   */

static struct {
    SDL_AudioDeviceID dev;
    int      rate;
    /* tone: square wave */
    uint32_t tone_phase, tone_step;   /* 16.16 fixed point, one period = 1<<16 */
    int64_t  tone_left;               /* output samples left, -1 = until stopped */
    /* samples: 8-bit unsigned PCM */
    const uint8_t *pcm;
    uint32_t pcm_len;
    uint64_t pcm_pos, pcm_step;       /* 32.32 fixed point */
    int      volume;                  /* 0..255 */
} A = { .volume = 128 };

static void audio_cb(void *ud, Uint8 *stream, int bytes) {
    (void)ud;
    int16_t *out = (int16_t *)stream;
    int n = bytes / 2;
    int vol = A.volume;
    for (int i = 0; i < n; i++) {
        int32_t s = 0;
        if (A.tone_left != 0 && A.tone_step) {
            s += (A.tone_phase & 0x8000u) ? -vol * 24 : vol * 24;
            A.tone_phase += A.tone_step;
            if (A.tone_left > 0) A.tone_left--;
        }
        if (A.pcm) {
            uint32_t idx = (uint32_t)(A.pcm_pos >> 32);
            if (idx >= A.pcm_len) {
                A.pcm = NULL;
            } else {
                s += ((int32_t)A.pcm[idx] - 128) * vol / 2;
                A.pcm_pos += A.pcm_step;
            }
        }
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        out[i] = (int16_t)s;
    }
}

static void audio_init(void) {
    if (!(E32_CAPS & E32_CAP_AUDIO) || G.headless) return;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        e32_log("[e32] no audio: %s", SDL_GetError());
        return;
    }
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = E32_AUDIO_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;
    want.callback = audio_cb;
    A.dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (!A.dev) {
        e32_log("[e32] no audio device: %s", SDL_GetError());
        return;
    }
    A.rate = have.freq;
    SDL_PauseAudioDevice(A.dev, 0);
}

void e32_tone(uint32_t freq_hz, uint32_t ms) {
    if (!A.dev) return;
    if (freq_hz > 20000) freq_hz = 20000;
    SDL_LockAudioDevice(A.dev);
    A.tone_step = (uint32_t)(((uint64_t)freq_hz << 16) / (uint32_t)A.rate);
    A.tone_phase = 0;
    A.tone_left = ms ? (int64_t)ms * A.rate / 1000 : -1;
    if (!freq_hz) A.tone_left = 0;
    SDL_UnlockAudioDevice(A.dev);
}

void e32_tone_stop(void) {
    if (!A.dev) return;
    SDL_LockAudioDevice(A.dev);
    A.tone_left = 0;
    SDL_UnlockAudioDevice(A.dev);
}

void e32_play_samples(const uint8_t *pcm, uint32_t len, uint32_t rate_hz) {
    if (!A.dev || !pcm || !len) return;
    if (rate_hz < 4000) rate_hz = 4000;
    if (rate_hz > 22050) rate_hz = 22050;
    SDL_LockAudioDevice(A.dev);
    A.pcm = pcm;
    A.pcm_len = len;
    A.pcm_pos = 0;
    A.pcm_step = ((uint64_t)rate_hz << 32) / (uint32_t)A.rate;
    SDL_UnlockAudioDevice(A.dev);
}

bool e32_audio_busy(void) {
    if (!A.dev) return false;
    SDL_LockAudioDevice(A.dev);
    bool busy = A.pcm != NULL || (A.tone_left != 0 && A.tone_step);
    SDL_UnlockAudioDevice(A.dev);
    return busy;
}

void e32_set_volume(uint8_t volume) {
    if (!A.dev) { A.volume = volume; return; }
    SDL_LockAudioDevice(A.dev);
    A.volume = volume;
    SDL_UnlockAudioDevice(A.dev);
}

/* ---------------------------------------------------------------------------------------- */
/* Input                                                                                   */

uint32_t e32_buttons(void) { return G.buttons; }
uint32_t e32_buttons_pressed(void) { return G.pressed; }
int e32_axis(int axis) { return (axis >= 0 && axis < 4) ? G.axis[axis] : 0; }

bool e32_touch(int *x, int *y) {
    if (!(E32_CAPS & E32_CAP_TOUCH) || !G.touch) return false;
    if (x) *x = G.tx;
    if (y) *y = G.ty;
    return true;
}

/* Same keys as the browser emulator (runtime/e32-runtime.js KEYMAP). */
static uint32_t key_bit(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_UP: return E32_BTN_UP;
    case SDL_SCANCODE_DOWN: return E32_BTN_DOWN;
    case SDL_SCANCODE_LEFT: return E32_BTN_LEFT;
    case SDL_SCANCODE_RIGHT: return E32_BTN_RIGHT;
    case SDL_SCANCODE_Z: return E32_BTN_A;
    case SDL_SCANCODE_X: return E32_BTN_B;
    case SDL_SCANCODE_A: return E32_BTN_X;
    case SDL_SCANCODE_S: return E32_BTN_Y;
    case SDL_SCANCODE_Q: return E32_BTN_L;
    case SDL_SCANCODE_W: return E32_BTN_R;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return E32_BTN_START;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return E32_BTN_SELECT;
    case SDL_SCANCODE_ESCAPE: return E32_BTN_MENU;
    default: return 0;
    }
}

/* SDL's controller layout is positional like the W3C standard gamepad the browser uses. */
static const struct { SDL_GameControllerButton b; uint32_t bit; } PAD_MAP[] = {
    { SDL_CONTROLLER_BUTTON_A, E32_BTN_A },
    { SDL_CONTROLLER_BUTTON_B, E32_BTN_B },
    { SDL_CONTROLLER_BUTTON_X, E32_BTN_X },
    { SDL_CONTROLLER_BUTTON_Y, E32_BTN_Y },
    { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, E32_BTN_L },
    { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, E32_BTN_R },
    { SDL_CONTROLLER_BUTTON_BACK, E32_BTN_SELECT },
    { SDL_CONTROLLER_BUTTON_START, E32_BTN_START },
    { SDL_CONTROLLER_BUTTON_GUIDE, E32_BTN_MENU },
    { SDL_CONTROLLER_BUTTON_DPAD_UP, E32_BTN_UP },
    { SDL_CONTROLLER_BUTTON_DPAD_DOWN, E32_BTN_DOWN },
    { SDL_CONTROLLER_BUTTON_DPAD_LEFT, E32_BTN_LEFT },
    { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, E32_BTN_RIGHT },
};

#define MAX_PADS 4
static SDL_GameController *pads[MAX_PADS];

static void pad_open(int index) {
    if (!SDL_IsGameController(index)) return;
    for (int i = 0; i < MAX_PADS; i++) {
        if (pads[i]) continue;
        pads[i] = SDL_GameControllerOpen(index);
        if (pads[i]) e32_log("[e32] pad connected: %s", SDL_GameControllerName(pads[i]));
        return;
    }
}

static void pad_close(SDL_JoystickID id) {
    for (int i = 0; i < MAX_PADS; i++) {
        if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == id) {
            e32_log("[e32] pad disconnected: %s", SDL_GameControllerName(pads[i]));
            SDL_GameControllerClose(pads[i]);
            pads[i] = NULL;
        }
    }
}

static void poll_pads(void) {
    static const SDL_GameControllerAxis AX[4] = {
        SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY, SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY,
    };
    uint32_t mask = 0;
    int axes[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < MAX_PADS; i++) {
        SDL_GameController *c = pads[i];
        if (!c) continue;
        for (size_t k = 0; k < sizeof PAD_MAP / sizeof PAD_MAP[0]; k++)
            if (SDL_GameControllerGetButton(c, PAD_MAP[k].b)) mask |= PAD_MAP[k].bit;
        for (int a = 0; a < 4; a++) {
            int v = SDL_GameControllerGetAxis(c, AX[a]) / 64; /* -512..511 */
            if (abs(v) > abs(axes[a])) axes[a] = v;
        }
    }
    /* the left stick also works as a d-pad, like the browser and Bluepad32 */
    if (axes[0] < -256) mask |= E32_BTN_LEFT;
    if (axes[0] > 256) mask |= E32_BTN_RIGHT;
    if (axes[1] < -256) mask |= E32_BTN_UP;
    if (axes[1] > 256) mask |= E32_BTN_DOWN;
    for (int a = 0; a < 4; a++) {
        if (abs(axes[a]) < 40) axes[a] = 0; /* dead zone */
        if (axes[a] < -512) axes[a] = -512;
        if (axes[a] > 511) axes[a] = 511;
        G.axis[a] = axes[a];
    }
    G.pad_buttons = mask;
}

static void set_touch_from_window(int wx, int wy) {
    /* With SDL_RenderSetLogicalSize, SDL already reports mouse positions in logical pixels. */
    G.tx = wx < 0 ? 0 : wx >= W ? W - 1 : wx;
    G.ty = wy < 0 ? 0 : wy >= H ? H - 1 : wy;
}

static void toggle_fullscreen(void) {
    if (!G.win) return;
    G.fullscreen = !G.fullscreen;
    SDL_SetWindowFullscreen(G.win, G.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    SDL_ShowCursor((E32_CAPS & E32_CAP_TOUCH) || !G.fullscreen ? SDL_ENABLE : SDL_DISABLE);
}

static void pump_events(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT: G.quit = true; break;
        case SDL_KEYDOWN:
            if (e.key.keysym.sym == SDLK_q && (e.key.keysym.mod & KMOD_CTRL)) { G.quit = true; break; }
            if (e.key.keysym.scancode == SDL_SCANCODE_F11 && !e.key.repeat) { toggle_fullscreen(); break; }
            G.keys |= key_bit(e.key.keysym.scancode);
            break;
        case SDL_KEYUP: G.keys &= ~key_bit(e.key.keysym.scancode); break;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) G.keys = 0;
            break;
        case SDL_MOUSEBUTTONDOWN:
            if (e.button.button == SDL_BUTTON_LEFT) { G.touch = true; set_touch_from_window(e.button.x, e.button.y); }
            break;
        case SDL_MOUSEBUTTONUP:
            if (e.button.button == SDL_BUTTON_LEFT) G.touch = false;
            break;
        case SDL_MOUSEMOTION:
            if (G.touch) set_touch_from_window(e.motion.x, e.motion.y);
            break;
        case SDL_CONTROLLERDEVICEADDED: pad_open(e.cdevice.which); break;
        case SDL_CONTROLLERDEVICEREMOVED: pad_close(e.cdevice.which); break;
        default: break;
        }
    }
}

static void sample_input(void) {
    if (!G.headless) {
        pump_events();
        poll_pads();
    }
    G.buttons = (G.keys | G.pad_buttons) & 0x1FFFu;
    G.pressed = G.buttons & ~G.prev_buttons;
    G.prev_buttons = G.buttons;
}

/* ---------------------------------------------------------------------------------------- */
/* Video                                                                                   */

static void send_band(int y, int rows, const uint16_t *px, void *ctx) {
    (void)ctx;
    memcpy(G.fb + (size_t)y * W, px, (size_t)rows * W * 2);
    G.fb_dirty = true;
}

static bool video_init(void) {
    if (G.headless) return true;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");          /* nearest neighbour */
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        e32_log("[e32] SDL video init failed: %s", SDL_GetError());
        return false;
    }
    const char *windowed = getenv("E32_WINDOWED");
    G.fullscreen = !(windowed && *windowed && *windowed != '0');
    SDL_DisplayMode dm;
    bool have_dm = SDL_GetDesktopDisplayMode(0, &dm) == 0;
    int scale = 1;
    const char *sc = getenv("E32_SCALE");
    if (sc && atoi(sc) > 0) {
        scale = atoi(sc);
    } else if (have_dm) {
        int sx = (dm.w * 9 / 10) / W, sy = (dm.h * 9 / 10) / H;
        scale = sx < sy ? sx : sy;
    }
    if (scale < 1) scale = 1;
    int x = SDL_WINDOWPOS_CENTERED, y = SDL_WINDOWPOS_CENTERED, ww = W * scale, wh = H * scale;
    if (G.fullscreen && have_dm) {
        /* Already the size of the screen: without a window manager (kiosk X, Xvfb) the
         * full-screen request is never answered, and the window must cover the screen anyway. */
        x = y = 0;
        ww = dm.w;
        wh = dm.h;
    }
    char title[128];
    snprintf(title, sizeof title, "%s - %s", E32_APP_NAME, E32_BOARD_NAME);
    G.win = SDL_CreateWindow(title, x, y, ww, wh,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                                 (G.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_BORDERLESS : 0));
    if (!G.win) {
        e32_log("[e32] could not open a window: %s", SDL_GetError());
        return false;
    }
    G.ren = SDL_CreateRenderer(G.win, -1, SDL_RENDERER_ACCELERATED);
    if (!G.ren) G.ren = SDL_CreateRenderer(G.win, -1, SDL_RENDERER_SOFTWARE);
    if (!G.ren) {
        e32_log("[e32] could not create a renderer: %s", SDL_GetError());
        return false;
    }
    SDL_RenderSetLogicalSize(G.ren, W, H);
    SDL_RenderSetIntegerScale(G.ren, SDL_TRUE);
    G.tex = SDL_CreateTexture(G.ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, W, H);
    if (!G.tex) {
        e32_log("[e32] could not create a texture: %s", SDL_GetError());
        return false;
    }
    SDL_ShowCursor((E32_CAPS & E32_CAP_TOUCH) || !G.fullscreen ? SDL_ENABLE : SDL_DISABLE);
    for (int i = 0; i < SDL_NumJoysticks(); i++) pad_open(i);
    SDL_RendererInfo ri;
    if (SDL_GetRendererInfo(G.ren, &ri) == 0) {
        int ww, wh;
        SDL_GetRendererOutputSize(G.ren, &ww, &wh);
        e32_log("[e32] video: %s, renderer %s, output %dx%d", SDL_GetCurrentVideoDriver(), ri.name, ww, wh);
    }
    return true;
}

static void present(void) {
    rr_present(send_band, NULL, &G.st);
    if (G.st.dropped) {
        e32_log("[e32] draw list overflow: %u commands dropped this frame (draw_list_bytes = %u). "
                "Draw less per frame, or use bigger primitives / tilemaps.",
                (unsigned)G.st.dropped, (unsigned)E32_DRAW_LIST_BYTES);
    }
    if (G.headless) return;
    if (G.fb_dirty) {
        SDL_UpdateTexture(G.tex, NULL, G.fb, W * 2);
        G.fb_dirty = false;
    }
    SDL_SetRenderDrawColor(G.ren, 0, 0, 0, 255);
    SDL_RenderClear(G.ren);
    SDL_RenderCopy(G.ren, G.tex, NULL, NULL);
    SDL_RenderPresent(G.ren);
}

static void write_screenshot(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { e32_log("[e32] screenshot: cannot write %s", path); return; }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = G.fb[i];
        int r5 = c >> 11, g6 = (c >> 5) & 63, b5 = c & 31;
        unsigned char px[3] = { (unsigned char)((r5 << 3) | (r5 >> 2)), (unsigned char)((g6 << 2) | (g6 >> 4)),
                                (unsigned char)((b5 << 3) | (b5 >> 2)) };
        fwrite(px, 1, 3, f);
    }
    fclose(f);
}

/* ---------------------------------------------------------------------------------------- */
/* Main loop                                                                               */

static bool env_on(const char *name) {
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0") != 0;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    setvbuf(stdout, NULL, _IOLBF, 0);
    G.headless = env_on("E32_HEADLESS");
    long max_frames = getenv("E32_FRAMES") ? atol(getenv("E32_FRAMES")) : -1;
    const char *shot = getenv("E32_SCREENSHOT");
    bool fps_log = env_on("E32_FPS_LOG");

    if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "[e32] SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    G.freq = SDL_GetPerformanceFrequency();
    G.t0 = SDL_GetPerformanceCounter();
    G.rng = hw_seed();
    storage_init();

    int nb = rr_band_count(H, E32_BAND_HEIGHT);
    rr_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.w = W;
    cfg.h = H;
    cfg.band_h = E32_BAND_HEIGHT;
    cfg.arena = (uint8_t *)aligned_alloc(8, (E32_DRAW_LIST_BYTES + 7) & ~7u);
    cfg.arena_bytes = E32_DRAW_LIST_BYTES;
    cfg.band = (uint16_t *)malloc((size_t)W * E32_BAND_HEIGHT * 2);
    cfg.band_hash = (uint64_t *)calloc((size_t)nb, sizeof(uint64_t));
    cfg.skip_unchanged = true;
    G.fb = (uint16_t *)calloc((size_t)W * H, 2);
    if (!cfg.arena || !cfg.band || !cfg.band_hash || !G.fb) {
        fprintf(stderr, "[e32] out of memory\n");
        return 1;
    }
    rr_setup(&cfg);

    if (!video_init()) {
        e32_log("[e32] no display. On the UNO Q, connect a monitor through a USB-C hub with video out "
                "(or run with E32_HEADLESS=1).");
        SDL_Quit();
        return 2;
    }
    audio_init();

    /* Same start-up line as the ESP32 HAL, so the IDE can tell what runs on the board. */
    e32_log("[e32] %s (%s), app \"%s\"", E32_BOARD_NAME, E32_BOARD_ID, E32_APP_NAME);

    sample_input();
    app_init();
    present();

    uint64_t last = now_us();
    uint64_t next = last;
    bool first = true;
    long frames = 0;
    uint64_t stat_t0 = last, stat_app = 0, stat_render = 0;
    uint32_t stat_frames = 0;
    while (!G.quit && (max_frames < 0 || frames < max_frames)) {
        uint64_t period = 1000000ull / (uint64_t)G.target_fps;
        if (!G.headless) {
            uint64_t t = now_us();
            if (t < next) {
                uint64_t wait = next - t;
                if (wait > 2000) SDL_Delay((Uint32)((wait - 1000) / 1000));
                while (now_us() < next) { /* spin the last millisecond for an even frame rate */ }
            }
        }
        uint64_t t = now_us();
        next = (t > next + period) ? t + period : next + period; /* don't try to catch up after a stall */
        uint32_t dt = first ? 0 : (uint32_t)((t - last) / 1000ull);
        if (G.headless) dt = first ? 0 : (uint32_t)(period / 1000ull);
        first = false;
        last = t;

        sample_input();
        uint64_t a0 = now_us();
        app_frame(dt);
        uint64_t a1 = now_us();
        present();
        uint64_t a2 = now_us();
        frames++;

        if (fps_log) {
            stat_frames++;
            stat_app += a1 - a0;
            stat_render += a2 - a1;
            if (a2 - stat_t0 >= 5000000ull) {
                double secs = (double)(a2 - stat_t0) / 1e6;
                e32_log("[e32] %.1f fps, app %.2f ms, render+present %.2f ms",
                        stat_frames / secs, stat_app / 1000.0 / stat_frames, stat_render / 1000.0 / stat_frames);
                stat_t0 = a2;
                stat_frames = 0;
                stat_app = stat_render = 0;
            }
        }
    }

    if (shot && *shot) write_screenshot(shot);
    if (A.dev) SDL_CloseAudioDevice(A.dev);
    for (int i = 0; i < MAX_PADS; i++) if (pads[i]) SDL_GameControllerClose(pads[i]);
    if (G.tex) SDL_DestroyTexture(G.tex);
    if (G.ren) SDL_DestroyRenderer(G.ren);
    if (G.win) SDL_DestroyWindow(G.win);
    SDL_Quit();
    return 0;
}
