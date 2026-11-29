// ui_demo: a small immediate-mode widget set for touch and pad.
//
// Widgets: two buttons (Beep, Run task), a progress bar, two toggles (Sound, Dark theme), a
// volume slider, a Reset button, a scrolling list (drag with a finger, flick for inertia, or
// use the d-pad), and text at scales 1-4.
//
// Pad / keyboard: UP / DOWN move the focus (the focused widget has an outline), A activates,
// LEFT / RIGHT drag the slider, RIGHT jumps to the list and LEFT back out of it; in the list
// UP / DOWN move the selection and A picks the item. Touch: tap / drag anything.
//
// Settings (sound, theme, volume, list selection) are saved with e32_file_write a moment
// after they change and loaded at start. When nothing changes the frame is identical to the
// previous one, so the HAL skips sending every band: an idle UI costs almost nothing.
#include <stdio.h>
#include <string.h>

#include "e32.h"

// ---- theme ------------------------------------------------------------------------------
struct Theme {
    e32_color bg, header, panel, text, dim, accent, accent_dark, track, knob, row_a, row_b, sel_text, focus;
};
static const Theme DARK = {
    E32_RGB(22, 24, 32),  E32_RGB(36, 40, 56),   E32_RGB(44, 48, 64),  E32_WHITE,
    E32_RGB(140, 146, 170), E32_RGB(64, 156, 255), E32_RGB(30, 90, 170), E32_RGB(70, 76, 96),
    E32_WHITE,            E32_RGB(34, 37, 50),   E32_RGB(40, 44, 58),  E32_WHITE,
    E32_RGB(255, 200, 60),
};
static const Theme LIGHT = {
    E32_RGB(232, 234, 240), E32_RGB(64, 156, 255), E32_RGB(255, 255, 255), E32_RGB(20, 22, 30),
    E32_RGB(100, 106, 126), E32_RGB(40, 120, 230), E32_RGB(20, 80, 170), E32_RGB(190, 194, 206),
    E32_WHITE,              E32_RGB(255, 255, 255), E32_RGB(242, 244, 248), E32_WHITE,
    E32_RGB(230, 120, 0),
};

// ---- settings ---------------------------------------------------------------------------
struct Settings {
    uint32_t magic;
    uint8_t sound, dark, volume, reserved;
    int16_t selected, pad;
};
static const uint32_t SETTINGS_MAGIC = 0x55494431;  // "UID1"
static Settings S = {SETTINGS_MAGIC, 1, 1, 60, 0, 0, 0};
static int32_t save_in_ms = -1;  // >= 0: save when it reaches 0

static void mark_dirty(void) { save_in_ms = 400; }
static void save_settings(void) {
    if (e32_file_write("settings.bin", &S, sizeof S) < 0) e32_log("ui_demo: could not save settings");
    else e32_log("ui_demo: saved volume=%d dark=%d sound=%d sel=%d", S.volume, S.dark, S.sound, S.selected);
}
static void apply_volume(void) { e32_set_volume((uint8_t)(S.volume * 255 / 100)); }

static void beep(uint32_t hz, uint32_t ms) {
    if (S.sound && S.volume > 0) e32_tone(hz, ms);
}

// ---- layout -----------------------------------------------------------------------------
struct Rect { int x, y, w, h; };
static bool inside(const Rect &r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

enum Widget { W_BEEP, W_TASK, W_SOUND, W_THEME, W_VOLUME, W_RESET, W_LIST, W_COUNT, W_NONE = -1 };
static const char *const WIDGET_NAME[W_COUNT] = {"Beep", "Run task", "Sound", "Dark theme", "Volume", "Reset", "List"};

static const int HEADER_H = 40;
static const Rect R_BEEP = {12, 52, 112, 36};
static const Rect R_TASK = {136, 52, 124, 36};
static const Rect R_PROGRESS = {12, 100, 248, 20};
static const Rect R_SOUND = {196, 134, 56, 28};   // toggle switches (rows: label left)
static const Rect R_THEME = {196, 168, 56, 28};
static const int SLIDER_X0 = 22, SLIDER_X1 = 250, SLIDER_Y = 222;  // track, knob centre row
static const Rect R_VOLUME = {12, 206, 248, 32};  // touch area of the slider
static const Rect R_RESET = {12, 244, 112, 28};
static const Rect R_LIST = {280, 56, 188, 214};
static const int ROW_H = 28;

static const char *const ITEMS[] = {
    "Mercury", "Venus",   "Earth",    "Moon",     "Mars",    "Phobos",  "Deimos",  "Ceres",
    "Jupiter", "Io",      "Europa",   "Ganymede", "Callisto", "Saturn", "Mimas",   "Enceladus",
    "Tethys",  "Dione",   "Rhea",     "Titan",    "Iapetus", "Uranus",  "Miranda", "Ariel",
    "Umbriel", "Titania", "Oberon",   "Neptune",  "Triton",  "Pluto",   "Charon",  "Eris",
};
static const int NITEMS = sizeof(ITEMS) / sizeof(ITEMS[0]);

// ---- state ------------------------------------------------------------------------------
static int focus = W_BEEP;
static int last_left_focus = W_BEEP;
static int active = W_NONE;           // widget held by the finger
static bool touch_was = false;
static int touch_x0, touch_y0;        // where the finger went down
static int beeps = 0;
static int task_ms = -1;              // >= 0 while the task runs
static int progress = 0;              // 0..100
static float list_scroll = 0, list_vel = 0;  // px, px/s
static float drag_scroll0 = 0;
static int last_touch_y = 0;
static bool dragged = false;
static char status[48] = "Ready";
static uint32_t repeat_ms = 0;        // d-pad auto-repeat
static float slider_acc = 0;

static int list_max_scroll(void) { const int m = NITEMS * ROW_H - R_LIST.h; return m > 0 ? m : 0; }
static void clamp_scroll(void) {
    if (list_scroll < 0) { list_scroll = 0; list_vel = 0; }
    if (list_scroll > list_max_scroll()) { list_scroll = (float)list_max_scroll(); list_vel = 0; }
}
static void list_show_selected(void) {
    const int top = S.selected * ROW_H, bot = top + ROW_H;
    if (top < list_scroll) list_scroll = (float)top;
    if (bot > list_scroll + R_LIST.h) list_scroll = (float)(bot - R_LIST.h);
    clamp_scroll();
}

static void set_status(const char *s) { snprintf(status, sizeof status, "%s", s); }

static void set_focus(int w) {
    if (w == focus) return;
    focus = w;
    if (w != W_LIST) last_left_focus = w;
    e32_log("ui_demo: focus %d (%s)", w, WIDGET_NAME[w]);
}

static void set_volume(int v) {
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    if (v == S.volume) return;
    if (v / 10 != S.volume / 10) beep(600 + v * 8, 12);  // a tick every 10 %
    S.volume = (uint8_t)v;
    apply_volume();
    mark_dirty();
}

static void activate(int w) {
    char buf[48];
    switch (w) {
    case W_BEEP:
        beeps++;
        beep(880, 90);
        snprintf(buf, sizeof buf, "Beep #%d", beeps);
        set_status(buf);
        break;
    case W_TASK:
        if (task_ms < 0) { task_ms = 0; progress = 0; set_status("Working..."); beep(440, 40); }
        break;
    case W_SOUND:
        S.sound = !S.sound;
        mark_dirty();
        beep(1200, 20);
        set_status(S.sound ? "Sound on" : "Sound off");
        break;
    case W_THEME:
        S.dark = !S.dark;
        mark_dirty();
        beep(1200, 20);
        set_status(S.dark ? "Dark theme" : "Light theme");
        break;
    case W_RESET:
        S.sound = 1; S.dark = 1; S.volume = 60; S.selected = 0;
        apply_volume();
        list_scroll = 0;
        beeps = 0;
        mark_dirty();
        beep(330, 120);
        set_status("Settings reset");
        break;
    case W_LIST:
        snprintf(buf, sizeof buf, "Picked %s", ITEMS[S.selected]);
        set_status(buf);
        e32_log("ui_demo: picked %s", ITEMS[S.selected]);
        beep(990, 50);
        break;
    default: break;
    }
}

static int hit_test(int x, int y) {
    if (inside(R_BEEP, x, y)) return W_BEEP;
    if (inside(R_TASK, x, y)) return W_TASK;
    if (inside(Rect{12, R_SOUND.y, 248, R_SOUND.h}, x, y)) return W_SOUND;  // the label row too
    if (inside(Rect{12, R_THEME.y, 248, R_THEME.h}, x, y)) return W_THEME;
    if (inside(R_VOLUME, x, y)) return W_VOLUME;
    if (inside(R_RESET, x, y)) return W_RESET;
    if (inside(R_LIST, x, y)) return W_LIST;
    return W_NONE;
}

static int slider_value_at(int x) { return ((x - SLIDER_X0) * 100 + (SLIDER_X1 - SLIDER_X0) / 2) / (SLIDER_X1 - SLIDER_X0); }

void app_init(void) {
    Settings s;
    if (e32_file_read("settings.bin", &s, sizeof s) == (int32_t)sizeof s && s.magic == SETTINGS_MAGIC) {
        S = s;
        if (S.volume > 100) S.volume = 100;
        if (S.selected < 0 || S.selected >= NITEMS) S.selected = 0;
        e32_log("ui_demo: settings loaded volume=%d dark=%d sound=%d sel=%d", S.volume, S.dark, S.sound, S.selected);
    } else {
        e32_log("ui_demo: settings default volume=%d", S.volume);
    }
    apply_volume();
    list_show_selected();
    e32_log("ui_demo: %dx%d, free heap %u", e32_screen_w(), e32_screen_h(), (unsigned)e32_free_heap());
}

// ---- input ------------------------------------------------------------------------------
static void handle_touch(float dt) {
    int tx = 0, ty = 0;
    const bool touching = e32_touch(&tx, &ty);
    if (touching && !touch_was) {  // finger down
        active = hit_test(tx, ty);
        touch_x0 = tx;
        touch_y0 = ty;
        last_touch_y = ty;
        dragged = false;
        if (active != W_NONE) set_focus(active);
        if (active == W_LIST) { drag_scroll0 = list_scroll; list_vel = 0; }
    }
    if (touching && active == W_VOLUME) set_volume(slider_value_at(tx));
    if (touching && active == W_LIST) {
        if (ty - touch_y0 > 6 || touch_y0 - ty > 6) dragged = true;
        if (dragged) {
            list_scroll = drag_scroll0 - (ty - touch_y0);
            if (dt > 0) list_vel = list_vel * 0.5f + 0.5f * (last_touch_y - ty) / dt;  // smoothed flick speed
            clamp_scroll();
        }
        last_touch_y = ty;
    }
    if (!touching && touch_was) {  // finger up: tx/ty are stale, use the last known position
        if (active == W_LIST) {
            if (!dragged) {
                const int row = (int)((touch_y0 - R_LIST.y + list_scroll) / ROW_H);
                if (row >= 0 && row < NITEMS) {
                    if (row != S.selected) { S.selected = (int16_t)row; mark_dirty(); }
                    activate(W_LIST);
                }
                list_vel = 0;
            } else {
                e32_log("ui_demo: list scroll %d", (int)list_scroll);
            }
        } else if (active != W_NONE && active != W_VOLUME) {
            activate(active);
        }
        active = W_NONE;
    }
    touch_was = touching;
}

static bool repeat(uint32_t held, uint32_t pressed, uint32_t mask, uint32_t dt_ms) {
    if (pressed & mask) { repeat_ms = 0; return true; }
    if (!(held & mask)) return false;
    repeat_ms += dt_ms;
    if (repeat_ms > 350) { repeat_ms -= 90; return true; }
    return false;
}

static void handle_pad(uint32_t dt_ms) {
    const uint32_t held = e32_buttons(), pressed = e32_buttons_pressed();
    if (focus == W_LIST) {
        if (repeat(held, pressed, E32_BTN_UP, dt_ms) && S.selected > 0) { S.selected--; list_show_selected(); mark_dirty(); }
        if (repeat(held, pressed, E32_BTN_DOWN, dt_ms) && S.selected < NITEMS - 1) { S.selected++; list_show_selected(); mark_dirty(); }
        if (pressed & E32_BTN_LEFT) set_focus(last_left_focus);
    } else {
        if (repeat(held, pressed, E32_BTN_UP, dt_ms) && focus > 0) set_focus(focus - 1);
        if (repeat(held, pressed, E32_BTN_DOWN, dt_ms) && focus < W_RESET) set_focus(focus + 1);
        if (focus == W_VOLUME) {  // hold LEFT / RIGHT: 60 % per second
            const int dir = (held & E32_BTN_RIGHT ? 1 : 0) - (held & E32_BTN_LEFT ? 1 : 0);
            if (pressed & (E32_BTN_LEFT | E32_BTN_RIGHT)) { set_volume(S.volume + dir); slider_acc = 0; }
            else if (dir) {
                slider_acc += dir * 60.0f * dt_ms / 1000.0f;
                const int step = (int)slider_acc;
                if (step) { set_volume(S.volume + step); slider_acc -= step; }
            }
        } else if (pressed & E32_BTN_RIGHT) {
            set_focus(W_LIST);
        }
    }
    if (pressed & E32_BTN_A) activate(focus);
    if (pressed & E32_BTN_START) activate(W_BEEP);
}

// ---- drawing ----------------------------------------------------------------------------
static const Theme *T = &DARK;

static void focus_ring(const Rect &r) {
    e32_draw_rect(r.x - 3, r.y - 3, r.w + 6, r.h + 6, T->focus);
    e32_draw_rect(r.x - 2, r.y - 2, r.w + 4, r.h + 4, T->focus);
}

static void draw_button(int w, const Rect &r, const char *label) {
    const bool down = active == w && touch_was && inside(r, touch_x0, touch_y0);
    const bool a_down = focus == w && (e32_buttons() & E32_BTN_A);
    const e32_color fill = (down || a_down) ? T->accent_dark : T->accent;
    e32_fill_rect(r.x, r.y + 2, r.w, r.h - 2, T->accent_dark);  // a little bevel underneath
    e32_fill_rect(r.x, r.y + ((down || a_down) ? 2 : 0), r.w, r.h - 2, fill);
    const int tw = e32_text_width(label, 2);
    e32_draw_text(r.x + (r.w - tw) / 2, r.y + (r.h - 2 - 16) / 2 + ((down || a_down) ? 2 : 0), label, E32_WHITE, E32_NO_BG, 2);
    if (focus == w) focus_ring(r);
}

static void draw_toggle(int w, const Rect &r, const char *label, bool on) {
    e32_draw_text(12, r.y + (r.h - 16) / 2, label, T->text, E32_NO_BG, 2);
    const int rad = r.h / 2;
    const e32_color c = on ? T->accent : T->track;
    e32_fill_circle(r.x + rad, r.y + rad, rad, c);
    e32_fill_circle(r.x + r.w - rad - 1, r.y + rad, rad, c);
    e32_fill_rect(r.x + rad, r.y, r.w - 2 * rad, r.h + 1, c);
    const int kx = on ? r.x + r.w - rad - 1 : r.x + rad;
    e32_fill_circle(kx, r.y + rad, rad - 4, T->knob);
    if (focus == w) focus_ring(r);
}

static void draw_slider(void) {
    char buf[24];
    snprintf(buf, sizeof buf, "Volume %d%%", S.volume);
    e32_draw_text(12, R_VOLUME.y - 2, buf, T->text, E32_NO_BG, 1);
    const int kx = SLIDER_X0 + (SLIDER_X1 - SLIDER_X0) * S.volume / 100;
    e32_fill_rect(SLIDER_X0, SLIDER_Y - 3, SLIDER_X1 - SLIDER_X0, 6, T->track);
    e32_fill_rect(SLIDER_X0, SLIDER_Y - 3, kx - SLIDER_X0, 6, T->accent);
    e32_fill_circle(kx, SLIDER_Y, 9, T->accent_dark);
    e32_fill_circle(kx, SLIDER_Y, 7, T->knob);
    if (focus == W_VOLUME) focus_ring(R_VOLUME);
}

static void draw_progress(void) {
    const Rect &r = R_PROGRESS;
    e32_fill_rect(r.x, r.y, r.w, r.h, T->track);
    e32_fill_rect(r.x, r.y, r.w * progress / 100, r.h, E32_RGB(60, 190, 110));
    char buf[16];
    if (task_ms < 0 && progress == 100) snprintf(buf, sizeof buf, "Done!");
    else snprintf(buf, sizeof buf, "%d%%", progress);
    e32_draw_text(r.x + (r.w - e32_text_width(buf, 2)) / 2, r.y + 2, buf, T->text, E32_NO_BG, 2);
}

static void draw_list(void) {
    const Rect &r = R_LIST;
    e32_draw_text(r.x, r.y - 11, "Planets & moons (drag)", T->dim, E32_NO_BG, 1);
    e32_fill_rect(r.x, r.y, r.w, r.h, T->panel);
    e32_set_clip(r.x, r.y, r.w, r.h);  // rows scroll in and out under the edges
    const int scroll = (int)list_scroll;
    const int first = scroll / ROW_H, last = (scroll + r.h - 1) / ROW_H;
    for (int i = first; i <= last && i < NITEMS; i++) {
        const int y = r.y + i * ROW_H - scroll;
        const bool sel = i == S.selected;
        e32_fill_rect(r.x, y, r.w, ROW_H, sel ? T->accent : (i & 1 ? T->row_b : T->row_a));
        char buf[8];
        snprintf(buf, sizeof buf, "%2d", i + 1);
        e32_draw_text(r.x + 6, y + 10, buf, sel ? T->sel_text : T->dim, E32_NO_BG, 1);
        e32_draw_text(r.x + 26, y + 6, ITEMS[i], sel ? T->sel_text : T->text, E32_NO_BG, 2);
    }
    e32_reset_clip();
    // scroll bar
    const int content = NITEMS * ROW_H;
    const int bh = r.h * r.h / content, by = r.y + (int)((r.h - bh) * list_scroll / list_max_scroll());
    e32_fill_rect(r.x + r.w - 4, by, 3, bh, T->dim);
    if (focus == W_LIST) focus_ring(r);
    else e32_draw_rect(r.x - 1, r.y - 1, r.w + 2, r.h + 2, T->track);
}

static void draw(void) {
    T = S.dark ? &DARK : &LIGHT;
    const int W = e32_screen_w(), H = e32_screen_h();
    e32_clear(T->bg);

    e32_fill_rect(0, 0, W, HEADER_H, T->header);
    e32_draw_text(12, 9, "UI Demo", E32_WHITE, E32_NO_BG, 3);
    e32_draw_text(W - 12 - e32_text_width(status, 2), 12, status, E32_WHITE, E32_NO_BG, 2);

    draw_button(W_BEEP, R_BEEP, "Beep");
    draw_button(W_TASK, R_TASK, task_ms >= 0 ? "Working" : "Run task");
    draw_progress();
    draw_toggle(W_SOUND, R_SOUND, "Sound", S.sound);
    draw_toggle(W_THEME, R_THEME, "Dark theme", S.dark);
    draw_slider();
    draw_button(W_RESET, R_RESET, "Reset");
    e32_draw_text(136, R_RESET.y + 10, "A=press  arrows=move", T->dim, E32_NO_BG, 1);
    draw_list();

    // text at several scales, bottoms aligned
    e32_draw_text(12, 300, "scale 1", T->dim, E32_NO_BG, 1);
    e32_draw_text(60, 292, "scale 2", T->text, E32_NO_BG, 2);
    e32_draw_text(152, 284, "Big", T->accent, E32_NO_BG, 3);
    e32_draw_text(214, 276, "XL", T->focus, E32_NO_BG, 4);
    e32_draw_text(280, 284, e32_board_name(), T->dim, E32_NO_BG, 1);
    char buf[40];
    snprintf(buf, sizeof buf, "%d items, focus: %s", NITEMS, WIDGET_NAME[focus]);
    e32_draw_text(280, 300, buf, T->dim, E32_NO_BG, 1);
    (void)H;
}

void app_frame(uint32_t dt_ms) {
    if (dt_ms > 100) dt_ms = 100;
    const float dt = dt_ms / 1000.0f;
    handle_touch(dt);
    handle_pad(dt_ms);

    // list inertia after a flick
    if (active != W_LIST && list_vel != 0) {
        list_scroll += list_vel * dt;
        list_vel *= 1.0f - (dt * 4 > 1 ? 1 : dt * 4);
        if (list_vel < 8 && list_vel > -8) list_vel = 0;
        clamp_scroll();
    }
    // the "task": fill the progress bar in 2.5 s
    if (task_ms >= 0) {
        task_ms += (int)dt_ms;
        progress = task_ms * 100 / 2500;
        if (progress >= 100) {
            progress = 100;
            task_ms = -1;
            set_status("Task done");
            beep(1320, 120);
            e32_log("ui_demo: task done");
        }
    }
    // save settings once they stop changing (and the finger is up)
    if (save_in_ms >= 0 && active == W_NONE) {
        save_in_ms -= (int32_t)dt_ms;
        if (save_in_ms < 0) save_settings();
    }
    draw();
}
