// Glowmoth: a small side-scrolling cave flyer.
//
// You are a moth carrying a lantern through an endless cave. The lantern burns down over
// time; catch sparks to keep it lit. Bats drift in from the right: touch one and you lose a
// life, but a FLASH of the lantern (costs light) burns every bat nearby into a spark. Walls
// and spikes hurt too. The cave narrows and speeds up the further you get, and new foes join
// along the way: spiders on threads, weaving wisps, then armored beetles that only dodging beats.
//
// Controls: d-pad / arrows move, A (Z key) = flash, START (Enter) = start / pause,
// MENU (Escape) or B (X key) when paused / game over = back to the title screen.
// Touch: drag to steer the moth, tap the lamp button (bottom right) to flash, tap to start.
//
// Drawing: the cave is an e32_tilemap of 16x16 PAL4 tiles (art.h) that scrolls one pixel
// at a time; the map is a ring of 31 columns shifted left whenever a whole tile has scrolled
// by. Only wall tiles are drawn (open space is E32_TILE_EMPTY over the clear colour), so a
// frame is typically ~200 tile commands (~4-5 KB of draw list; the worst case, 7 rock rows
// top and bottom, is ~9 KB of the 16 KB) and bands with nothing moving are skipped. Movement uses dt_ms, so the game plays the same at 30 or 60 fps.
#include <math.h>
#include <string.h>
#include <stdio.h>

#include "art.h"
#include "e32.h"

using namespace art;

// ---- layout -----------------------------------------------------------------------------
static const int HUD_H = 16;
static const int ROWS = 19;           // (320 - HUD_H) / 16
static const int COLS = 31;           // 480 / 16 + 1 for the partially visible column
static int W = 480, H = 320;

static const e32_color CAVE_BG = E32_RGB(14, 10, 26);
static const e32_color HUD_BG = E32_RGB(6, 4, 12);

// ---- cave -------------------------------------------------------------------------------
static uint16_t cave[ROWS * COLS];
static uint8_t col_top[COLS], col_bot[COLS];  // solid rows from the top / bottom, per column
static int gen_top = 2, gen_bot = 2;          // random-walk state of the generator
static float scroll_px = 0;                   // 0..15, pixel offset into column 0
static const e32_tilemap CAVE_MAP = {&TILESET, CELL, CELL, COLS, ROWS, cave};

static uint32_t rnd(uint32_t n) { return e32_random() % n; }

static const int GAP_START = 15, GAP_END = 7;  // widest open rows allowed: at the start / at the end
static int min_gap = 12;         // open rows at least; shrinks with difficulty
static int max_gap = GAP_START;  // open rows at most; shrinks with difficulty, squeezing the walls in

static void gen_column(int c) {
    if (rnd(3) == 0) gen_top += (int)rnd(3) - 1;
    if (rnd(3) == 0) gen_bot += (int)rnd(3) - 1;
    if (gen_top < 1) gen_top = 1;
    if (gen_bot < 1) gen_bot = 1;
    while (ROWS - gen_top - gen_bot < min_gap) {
        if (gen_top > gen_bot) gen_top--; else gen_bot--;
    }
    // The cave narrows: grow the thinner wall (one row per column at most, since max_gap
    // drops one step at a time), so the tunnel still wanders up and down.
    while (ROWS - gen_top - gen_bot > max_gap) {
        if (gen_top < gen_bot || (gen_top == gen_bot && rnd(2))) gen_top++; else gen_bot++;
    }
    while (gen_top > 7) gen_top--;
    while (gen_bot > 7) gen_bot--;
    col_top[c] = (uint8_t)gen_top;
    col_bot[c] = (uint8_t)gen_bot;
    for (int r = 0; r < ROWS; r++) {
        uint16_t t = E32_TILE_EMPTY;
        if (r < gen_top - 1 || r > ROWS - gen_bot) t = rnd(14) == 0 ? T_CRYSTAL : T_ROCK;
        else if (r == gen_top - 1) t = rnd(6) == 0 ? T_CEIL_GLOW : T_CEIL;
        else if (r == ROWS - gen_bot) t = rnd(7) == 0 ? T_FLOOR_SHROOM : T_FLOOR;
        cave[r * COLS + c] = t;
    }
    // spikes, only where the gap can afford it
    const int gap = ROWS - gen_top - gen_bot;
    if (gap > GAP_END && rnd(8) == 0) cave[gen_top * COLS + c] = T_STALACTITE;
    else if (gap > GAP_END && rnd(8) == 0) cave[(ROWS - gen_bot - 1) * COLS + c] = T_STALAGMITE;
}

static void shift_cave(void) {
    for (int r = 0; r < ROWS; r++) memmove(&cave[r * COLS], &cave[r * COLS + 1], (COLS - 1) * sizeof(uint16_t));
    memmove(col_top, col_top + 1, COLS - 1);
    memmove(col_bot, col_bot + 1, COLS - 1);
    gen_column(COLS - 1);
}

static void reset_cave(void) {
    gen_top = gen_bot = 2;
    min_gap = 12;
    max_gap = GAP_START;
    scroll_px = 0;
    for (int c = 0; c < COLS; c++) gen_column(c);
}

// Is screen pixel (x, y) inside rock?
static bool solid_at(float fx, float fy) {
    const int x = (int)(fx + scroll_px), y = (int)fy - HUD_H;
    if (y < 0) return true;
    if (y >= ROWS * CELL) return true;
    const int c = x / CELL, r = y / CELL;
    if (c < 0 || c >= COLS) return false;
    const uint16_t t = cave[r * COLS + c];
    if (t == E32_TILE_EMPTY) return false;
    if (t == T_STALACTITE || t == T_STALAGMITE) {  // spikes: a narrow triangle
        const int lx = x % CELL, ly = y % CELL;
        const int depth = t == T_STALACTITE ? ly : CELL - 1 - ly;  // 0 at the base
        const int half = 7 - depth / 2;
        return depth < 14 && lx >= 7 - half && lx <= 8 + half;
    }
    return true;
}

// Middle of the open gap at screen x (for spawning / respawning).
static float gap_center_y(float sx) {
    int c = (int)((sx + scroll_px) / CELL);
    if (c < 0) c = 0;
    if (c >= COLS) c = COLS - 1;
    return HUD_H + (col_top[c] + (ROWS - col_bot[c] - col_top[c]) / 2.0f) * CELL;
}
static float gap_random_y(float sx) {
    int c = (int)((sx + scroll_px) / CELL);
    if (c >= COLS) c = COLS - 1;
    const int open = ROWS - col_bot[c] - col_top[c];
    return HUD_H + (col_top[c] + 1 + (float)rnd((uint32_t)(open > 2 ? open - 2 : 1) * CELL) / CELL) * CELL;
}

// ---- sound: a tiny note queue on the single tone channel --------------------------------
struct Note { uint16_t hz, ms; };
static Note sfx_q[8];
static int sfx_n = 0, sfx_i = 0;
static int32_t sfx_left = 0;

template <size_t N>
static void sfx(const Note (&notes)[N]) {
    sfx_n = (int)(N > 8 ? 8 : N);
    memcpy(sfx_q, notes, sizeof(Note) * sfx_n);
    sfx_i = 0;
    sfx_left = sfx_q[0].ms;
    e32_tone(sfx_q[0].hz, sfx_q[0].ms);
}
static void sfx_update(uint32_t dt) {
    if (sfx_i >= sfx_n) return;
    sfx_left -= (int32_t)dt;
    if (sfx_left > 0) return;
    if (++sfx_i >= sfx_n) return;
    sfx_left = sfx_q[sfx_i].ms;
    e32_tone(sfx_q[sfx_i].hz, sfx_q[sfx_i].ms);
}
static const Note SFX_START[] = {{523, 70}, {659, 70}, {784, 70}, {1047, 120}};
static const Note SFX_SPARK[] = {{1319, 35}, {1760, 55}};
static const Note SFX_FLASH[] = {{500, 25}, {800, 25}, {1200, 25}, {1700, 60}};
static const Note SFX_BURN[] = {{1100, 30}, {700, 30}, {1400, 50}};
static const Note SFX_HIT[] = {{240, 70}, {180, 90}, {120, 200}};
static const Note SFX_OVER[] = {{392, 160}, {330, 160}, {262, 160}, {196, 420}};
static const Note SFX_PAUSE[] = {{880, 40}, {660, 60}};
static const Note SFX_LOW[] = {{300, 40}};
static const Note SFX_NEW_FOE[] = {{330, 60}, {311, 60}, {330, 60}, {247, 140}};

// ---- game state -------------------------------------------------------------------------
enum State { TITLE, PLAY, DYING, PAUSED, GAME_OVER };
static State state = TITLE;
static uint32_t state_ms = 0;  // time in the current state

struct Ent { float x, y, vx, vy, t; uint8_t kind, alive; };
// Spider: vy = thread anchor y, vx = drop depth. Wisp: vy = centre line, vx = amplitude.
// Beetle: t < BEETLE_WARN_S = aiming off screen (a "!" warns), then charges; flash can't burn it.
enum { E_SPARK = 1, E_BAT, E_SPIDER, E_WISP, E_BEETLE };
static const float BEETLE_WARN_S = 0.9f;

// New foes join as the run goes on: distance flown (px) that unlocks each one.
struct Foe { float at; const char *name, *hint; };
static const Foe FOES[] = {
    {2000, "SPIDERS", "they drop from the ceiling"},
    {5000, "WISPS", "they weave up and down"},
    {9000, "BEETLES", "armored: flash won't stop them, dodge!"},
};
static const int FOE_COUNT = sizeof FOES / sizeof FOES[0];
static int foes_unlocked;          // how many of FOES can spawn now
static int32_t foe_ms, banner_ms;  // next foe spawn; "NEW FOE" banner time left
static const int MAX_ENTS = 24;
static Ent ents[MAX_ENTS];

static float mx, my, mvx, mvy;     // moth centre and velocity
static bool face_left = false;
static float light;                // 0..100
static int lives;
static uint32_t score, bonus, hiscore = 0, best_at_start = 0;
static float dist_px;              // distance flown (score + difficulty)
static float speed;                // cave scroll speed, px/s
static int32_t invuln_ms, flash_ms, flash_cool_ms, spark_ms, bat_ms, low_beep_ms;
static bool new_record = false;
static uint32_t anim_ms = 0;

static const int FLASH_MS = 320, FLASH_R = 84;
static const int LAMP_X = 480 - 34, LAMP_Y = 320 - 34, LAMP_R = 24;  // touch flash button

static bool touch_was = false;
static bool flash_touch_latched = false;

struct SaveData { uint32_t magic, hiscore; };
static const uint32_t SAVE_MAGIC = 0x474D5448;  // "GMTH"

static void load_hiscore(void) {
    SaveData s;
    if (e32_file_read("hiscore.bin", &s, sizeof s) == (int32_t)sizeof s && s.magic == SAVE_MAGIC) {
        hiscore = s.hiscore;
        e32_log("arcade: hiscore %u", (unsigned)hiscore);
    }
}
static void save_hiscore(void) {
    const SaveData s = {SAVE_MAGIC, hiscore};
    if (e32_file_write("hiscore.bin", &s, sizeof s) < 0) e32_log("arcade: could not save the high score");
}

static void set_state(State s) { state = s; state_ms = 0; }

static Ent *spawn(uint8_t kind, float x, float y) {
    for (Ent &e : ents)
        if (!e.alive) {
            e = Ent{x, y, 0, 0, (float)rnd(1000) / 1000.0f, kind, 1};
            return &e;
        }
    return nullptr;
}

static void respawn_moth(void) {
    mx = 90;
    my = gap_center_y(mx);
    mvx = mvy = 0;
    light = 100;
    invuln_ms = 2000;
    flash_ms = 0;
    for (Ent &e : ents)  // clear foes close to the respawn point
        if (e.alive && e.kind != E_SPARK && e.x < 220) e.alive = 0;
}

static void new_game(void) {
    memset(ents, 0, sizeof ents);
    reset_cave();
    lives = 3;
    score = 0;
    bonus = 0;
    dist_px = 0;
    speed = 70;
    spark_ms = 600;
    bat_ms = 2500;
    foes_unlocked = 0;
    foe_ms = 0;
    banner_ms = 0;
    flash_cool_ms = 0;
    low_beep_ms = 0;
    new_record = false;
    best_at_start = hiscore;
    respawn_moth();
    set_state(PLAY);
    sfx(SFX_START);
    e32_log("arcade: start");
}

static void lose_life(const char *why) {
    if (invuln_ms > 0 || state != PLAY) return;
    lives--;
    sfx(SFX_HIT);
    e32_log("arcade: hit (%s), lives=%d", why, lives);
    set_state(DYING);
}

static void do_flash(void) {
    if (flash_cool_ms > 0 || light < 8) return;
    light -= 15;
    if (light < 0) light = 0;
    flash_ms = FLASH_MS;
    flash_cool_ms = 450;
    sfx(SFX_FLASH);
}

void app_init(void) {
    W = e32_screen_w();
    H = e32_screen_h();
    reset_cave();
    load_hiscore();
    mx = 120;
    my = H / 2;
    e32_log("arcade: Glowmoth on %s, free heap %u", e32_board_name(), (unsigned)e32_free_heap());
}

// Back to the title screen (high score is kept; the run is dropped).
static void go_title(void) {
    memset(ents, 0, sizeof ents);
    reset_cave();
    mx = 120;
    my = H / 2;
    set_state(TITLE);
    sfx(SFX_PAUSE);
}

// ---- update -----------------------------------------------------------------------------
static void spawn_foe(uint8_t kind) {
    const float sx = (float)W + 8;
    const int c = COLS - 1;  // the column entering on the right
    const float open = (float)(ROWS - col_top[c] - col_bot[c]) * CELL;
    if (kind == E_SPIDER) {
        const float anchor = HUD_H + col_top[c] * CELL;
        Ent *e = spawn(E_SPIDER, sx, anchor + 10);
        if (e) { e->vy = anchor; e->vx = open * 0.75f - 12; e->t = 0; }
    } else if (kind == E_WISP) {
        Ent *e = spawn(E_WISP, sx, gap_center_y(sx - 16));
        if (e) { e->vy = e->y; e->vx = open / 2 - 14 < 48 ? open / 2 - 14 : 48; }
    } else {
        Ent *e = spawn(E_BEETLE, (float)W + 12, my);
        if (e) e->t = 0;
    }
}

static void scroll_cave(float px) {
    scroll_px += px;
    while (scroll_px >= CELL) {
        scroll_px -= CELL;
        shift_cave();
    }
}

static void update_play(float dt, uint32_t held, uint32_t pressed, bool touching, int tx, int ty) {
    const int32_t dms = (int32_t)(dt * 1000);
    // difficulty
    dist_px += speed * dt;
    speed = 70 + dist_px / 160.0f;
    if (speed > 170) speed = 170;
    max_gap = GAP_START - (int)(dist_px / 1500);  // one row narrower every ~1500 px
    if (max_gap < GAP_END) max_gap = GAP_END;
    min_gap = 12 - (int)(dist_px / 2000);
    if (min_gap < GAP_END - 1) min_gap = GAP_END - 1;
    if (min_gap > max_gap) min_gap = max_gap;
    scroll_cave(speed * dt);

    // steering: pad sets a target velocity, touch pulls the moth toward the finger
    float tvx = 0, tvy = 0;
    const float MOVE = 170;
    if (held & E32_BTN_LEFT) tvx -= MOVE;
    if (held & E32_BTN_RIGHT) tvx += MOVE;
    if (held & E32_BTN_UP) tvy -= MOVE;
    if (held & E32_BTN_DOWN) tvy += MOVE;
    const int ax = e32_axis(E32_AXIS_LX), ay = e32_axis(E32_AXIS_LY);
    if (ax > 64 || ax < -64) tvx = MOVE * ax / 512.0f;
    if (ay > 64 || ay < -64) tvy = MOVE * ay / 512.0f;
    const bool on_lamp = touching && (tx - LAMP_X) * (tx - LAMP_X) + (ty - LAMP_Y) * (ty - LAMP_Y) <= (LAMP_R + 8) * (LAMP_R + 8);
    if (touching && !on_lamp && !flash_touch_latched) {
        const float dx = tx - mx, dy = (ty - 24) - my;  // aim a little above the finger
        tvx = dx * 6;
        tvy = dy * 6;
        if (tvx > MOVE * 1.3f) tvx = MOVE * 1.3f;
        if (tvx < -MOVE * 1.3f) tvx = -MOVE * 1.3f;
        if (tvy > MOVE * 1.3f) tvy = MOVE * 1.3f;
        if (tvy < -MOVE * 1.3f) tvy = -MOVE * 1.3f;
    }
    const float k = dt * 10 > 1 ? 1 : dt * 10;
    mvx += (tvx - mvx) * k;
    mvy += (tvy - mvy) * k;
    mx += mvx * dt;
    my += mvy * dt;
    if (mvx < -20) face_left = true;
    if (mvx > 20) face_left = false;
    if (mx < 12) mx = 12;
    if (mx > W - 60) mx = (float)(W - 60);
    if (my < HUD_H + 8) my = HUD_H + 8;
    if (my > H - 8) my = (float)(H - 8);

    if (pressed & E32_BTN_A) do_flash();
    if (on_lamp && !touch_was) { do_flash(); flash_touch_latched = true; }
    if (!touching) flash_touch_latched = false;

    // lantern
    light -= 3.2f * dt;
    if (light < 25 && (low_beep_ms -= dms) <= 0) { sfx(SFX_LOW); low_beep_ms = 900; }
    if (light <= 0) { light = 0; lose_life("lantern out"); }
    if (invuln_ms > 0) invuln_ms -= dms;
    if (flash_ms > 0) flash_ms -= dms;
    if (flash_cool_ms > 0) flash_cool_ms -= dms;

    // spawning
    if ((spark_ms -= dms) <= 0) {
        spawn(E_SPARK, (float)W + 8, gap_random_y((float)W - 8));
        spark_ms = 700 + (int32_t)rnd(900);
    }
    if ((bat_ms -= dms) <= 0) {
        Ent *b = spawn(E_BAT, (float)W + 8, gap_random_y((float)W - 8));
        if (b) b->vx = -(30 + (float)rnd(40));
        int32_t gapms = 2600 - (int32_t)(dist_px / 8);
        if (gapms < 700) gapms = 700;
        bat_ms = gapms + (int32_t)rnd(800);
    }
    while (foes_unlocked < FOE_COUNT && dist_px >= FOES[foes_unlocked].at) {
        foes_unlocked++;
        banner_ms = 2800;
        foe_ms = 1200;  // the new foe shows up right after its banner appears
        sfx(SFX_NEW_FOE);
        e32_log("arcade: new foe %s", FOES[foes_unlocked - 1].name);
    }
    if (banner_ms > 0) banner_ms -= dms;
    if (foes_unlocked > 0 && (foe_ms -= dms) <= 0) {
        // the newest foe is a bit more likely, so it gets introduced properly
        const int pick = rnd(3) == 0 ? foes_unlocked - 1 : (int)rnd((uint32_t)foes_unlocked);
        spawn_foe((uint8_t)(E_SPIDER + pick));
        int32_t gapms = 4200 - (int32_t)(dist_px / 6);
        if (gapms < 1300) gapms = 1300;
        foe_ms = gapms + (int32_t)rnd(1500);
    }

    // entities
    const float fr = FLASH_R * (1.0f - (float)flash_ms / FLASH_MS);  // ring radius now
    for (Ent &e : ents) {
        if (!e.alive) continue;
        e.t += dt;
        if (e.kind == E_SPARK) {
            e.x -= speed * dt;
            e.y += (e.t - (int)e.t < 0.5f ? 8 : -8) * dt;  // gentle bob
            // the lantern pulls sparks in a little
            const float dx = mx - e.x, dy = my - e.y, d2 = dx * dx + dy * dy;
            if (d2 < 60 * 60) { e.x += dx * 2.5f * dt; e.y += dy * 2.5f * dt; }
            if (d2 < 14 * 14 && state == PLAY) {
                e.alive = 0;
                light += 11;
                if (light > 100) light = 100;
                bonus += 25;
                sfx(SFX_SPARK);
            }
        } else {
            if (e.kind == E_BAT) {
                // bats drift left and lazily home in on the moth's height, with a flap wobble
                e.vy += ((my > e.y ? 40.f : -40.f) - e.vy) * dt;
                e.x += (e.vx - speed * 0.6f) * dt;
                e.y += (e.vy + 26.0f * ((int)(e.t * 4) % 2 ? 1 : -1)) * dt;
            } else if (e.kind == E_SPIDER) {
                // scrolls with the rock it hangs from; drops down and climbs back up its thread
                e.x -= speed * dt;
                e.y = e.vy + 10 + e.vx * (0.5f - 0.5f * cosf(e.t * 2.2f));
            } else if (e.kind == E_WISP) {
                // faster than the cave, weaving through it (walls don't stop a ghost)
                e.x -= (speed * 0.5f + 70) * dt;
                e.y = e.vy + sinf(e.t * 3.5f) * e.vx;
            } else {  // E_BEETLE: aim at the moth's height off screen, then charge
                if (e.t < BEETLE_WARN_S) e.y += (my - e.y) * 3 * dt;
                else e.x -= (speed + 250) * dt;
            }
            const float dx = mx - e.x, dy = my - e.y, d2 = dx * dx + dy * dy;
            if (flash_ms > 0 && e.kind != E_BEETLE && d2 < (fr + 10) * (fr + 10)) {
                bonus += e.kind == E_BAT ? 50 : 75;
                e.kind = E_SPARK;  // burned: it drops a spark
                e.t = 0;
                sfx(SFX_BURN);
                continue;
            }
            static const char *const WHY[] = {"", "", "bat", "spider", "wisp", "beetle"};
            if (d2 < 11 * 11) lose_life(WHY[e.kind]);
        }
        if (e.x < -20 || e.y < 0 || e.y > H + 16) e.alive = 0;
    }

    // walls: test a few points of the moth's body
    if (invuln_ms <= 0 && state == PLAY) {
        static const int8_t P[][2] = {{-6, 0}, {6, 0}, {0, -3}, {0, 3}, {-4, -2}, {4, 2}};
        for (const auto &p : P)
            if (solid_at(mx + p[0], my + p[1])) { lose_life("wall"); break; }
    }
    score = (uint32_t)(dist_px / 8) + bonus;
}

// ---- drawing ----------------------------------------------------------------------------
static void text_center(const char *t, int y, e32_color fg, int scale) {
    e32_draw_text((W - e32_text_width(t, scale)) / 2, y, t, fg, E32_NO_BG, scale);
}
static void text_center_shadow(const char *t, int y, e32_color fg, e32_color shadow, int scale) {
    const int x = (W - e32_text_width(t, scale)) / 2, o = scale / 2 > 0 ? scale / 2 : 1;
    e32_draw_text(x + o, y + o, t, shadow, E32_NO_BG, scale);
    e32_draw_text(x, y, t, fg, E32_NO_BG, scale);
}
static void panel(int x, int y, int w, int h) {
    e32_fill_rect(x, y, w, h, HUD_BG);
    e32_draw_rect(x, y, w, h, E32_RGB(118, 104, 146));
    e32_draw_rect(x + 2, y + 2, w - 4, h - 4, E32_RGB(44, 36, 62));
}

static void draw_world(void) {
    e32_clear(CAVE_BG);
    e32_draw_tilemap(&CAVE_MAP, 0, HUD_H, (int)scroll_px, 0);
    for (int i = 0; i < MAX_ENTS; i++) {
        const Ent &e = ents[i];
        if (!e.alive) continue;
        const int x = (int)e.x - CELL / 2, y = (int)e.y - CELL / 2;
        if (e.kind == E_SPARK) {
            draw_sprite(((anim_ms / 110 + i) & 1) ? S_SPARK_BIG : S_SPARK_SMALL, x, y, E32_FLIP_NONE);
        } else if (e.kind == E_BAT) {
            const uint32_t flip = mx > e.x ? E32_FLIP_X : E32_FLIP_NONE;  // bats turn to face the moth
            draw_sprite(((anim_ms / 140 + i) & 1) ? S_BAT_UP : S_BAT_DOWN, x, y, flip);
        } else if (e.kind == E_SPIDER) {
            e32_draw_line((int)e.x, (int)e.vy, (int)e.x, (int)e.y - 6, E32_RGB(150, 140, 180));
            draw_sprite(S_SPIDER, x, y, ((anim_ms / 220 + i) & 1) ? E32_FLIP_X : E32_FLIP_NONE);
        } else if (e.kind == E_WISP) {
            draw_sprite(((anim_ms / 120 + i) & 1) ? S_WISP_A : S_WISP_B, x, y, E32_FLIP_NONE);
        } else if (e.t < BEETLE_WARN_S) {  // beetle about to charge: a blinking warning at the edge
            if ((anim_ms / 120) % 2) {
                e32_fill_rect(W - 22, (int)e.y - 10, 18, 20, E32_RGB(120, 20, 30));
                e32_draw_text(W - 18, (int)e.y - 8, "!", E32_YELLOW, E32_NO_BG, 2);
            }
        } else {
            draw_sprite(((anim_ms / 60 + i) & 1) ? S_BEETLE_A : S_BEETLE_B, x, y, E32_FLIP_NONE);
        }
    }
}

static void draw_moth(void) {
    const bool blink = invuln_ms > 0 && state == PLAY && (anim_ms / 90) % 2;
    if (!blink) {
        uint32_t flags = face_left ? E32_FLIP_X : E32_FLIP_NONE;
        if (state == DYING) flags |= E32_FLIP_Y;
        draw_sprite((anim_ms / 80) % 2 ? S_MOTH_UP : S_MOTH_DOWN, (int)mx - CELL / 2, (int)my - CELL / 2, flags);
    }
    if (state == PLAY || state == PAUSED) {
        // the lantern's reach: a faint ring that shrinks as the light burns down
        const e32_color glow = light > 25 ? E32_RGB(90, 76, 30) : E32_RGB(110, 30, 30);
        e32_draw_circle((int)mx, (int)my + 4, 14 + (int)(light / 6), glow);
    }
    if (flash_ms > 0) {
        const int r = (int)(FLASH_R * (1.0f - (float)flash_ms / FLASH_MS));
        e32_draw_circle((int)mx, (int)my, r, E32_WHITE);
        if (r > 3) e32_draw_circle((int)mx, (int)my, r - 3, E32_YELLOW);
        if (r > 7) e32_draw_circle((int)mx, (int)my, r - 7, E32_ORANGE);
    }
}

static void draw_hud(void) {
    char buf[32];
    e32_fill_rect(0, 0, W, HUD_H, HUD_BG);
    snprintf(buf, sizeof buf, "SCORE %06u", (unsigned)score);
    e32_draw_text(4, 0, buf, E32_WHITE, E32_NO_BG, 2);
    snprintf(buf, sizeof buf, "HI %06u", (unsigned)(score > hiscore ? score : hiscore));
    e32_draw_text(164, 0, buf, E32_RGB(150, 140, 180), E32_NO_BG, 2);
    for (int i = 0; i < lives; i++) draw_sprite(S_HEART, 282 + i * 16, 1, E32_FLIP_NONE);
    const int bx = 346, bw = W - bx - 4;
    e32_draw_rect(bx, 2, bw, 12, E32_RGB(118, 104, 146));
    const e32_color lc = light > 50 ? E32_YELLOW : light > 25 ? E32_ORANGE : E32_RED;
    e32_fill_rect(bx + 2, 4, (int)((bw - 4) * light / 100), 8, lc);
    if (e32_has(E32_CAP_TOUCH) && (state == PLAY || state == PAUSED)) {  // the touch flash button
        const bool ready = flash_cool_ms <= 0 && light >= 8;
        e32_draw_circle(LAMP_X, LAMP_Y, LAMP_R, E32_RGB(118, 104, 146));
        e32_fill_circle(LAMP_X, LAMP_Y, LAMP_R - 6, ready ? E32_RGB(120, 96, 20) : E32_RGB(44, 36, 62));
        e32_draw_text(LAMP_X - 11, LAMP_Y - 4, "LAMP", ready ? E32_YELLOW : E32_GRAY, E32_NO_BG, 1);
    }
}

static void draw_title(void) {
    char buf[32];
    panel(40, 48, W - 80, 236);
    text_center_shadow("GLOWMOTH", 66, E32_YELLOW, E32_RGB(110, 56, 150), 6);
    text_center("a lantern in an endless cave", 124, E32_RGB(176, 112, 220), 2);
    // a moth fluttering under the title
    const int t = (int)(anim_ms % 4000);
    const int fx = W / 2 - 100 + (t < 2000 ? t : 4000 - t) / 10;
    draw_sprite((anim_ms / 80) % 2 ? S_MOTH_UP : S_MOTH_DOWN, fx - 8, 150, t < 2000 ? E32_FLIP_NONE : E32_FLIP_X);
    draw_sprite(S_SPARK_BIG, fx + (t < 2000 ? 26 : -42), 148, E32_FLIP_NONE);
    snprintf(buf, sizeof buf, "HIGH SCORE %06u", (unsigned)hiscore);
    text_center(buf, 180, E32_WHITE, 2);
    if ((anim_ms / 500) % 2 == 0) text_center(e32_has(E32_CAP_TOUCH) ? "PRESS START OR TAP" : "PRESS START", 206, E32_YELLOW, 2);
    text_center("D-PAD/ARROWS: FLY    A/Z: FLASH    START/ENTER: PAUSE", 236, E32_GRAY, 1);
    text_center("Catch sparks to keep your lantern lit.", 250, E32_GRAY, 1);
    text_center("Flash to burn bats. Avoid walls and spikes.", 262, E32_GRAY, 1);
}

static void draw_game_over(void) {
    char buf[32];
    panel(90, 86, W - 180, 150);
    text_center_shadow("GAME OVER", 102, E32_RED, E32_RGB(60, 10, 20), 4);
    snprintf(buf, sizeof buf, "SCORE %06u", (unsigned)score);
    text_center(buf, 148, E32_WHITE, 2);
    if (new_record && (anim_ms / 300) % 2 == 0) text_center("NEW HIGH SCORE!", 172, E32_YELLOW, 2);
    else if (!new_record) {
        snprintf(buf, sizeof buf, "BEST %06u", (unsigned)hiscore);
        text_center(buf, 172, E32_GRAY, 2);
    }
    if (state_ms > 1000) {
        text_center("PRESS START", 198, E32_RGB(176, 112, 220), 2);
        text_center("B/X OR ESC: MENU", 220, E32_GRAY, 1);
    }
}

static void draw(void) {
    draw_world();
    switch (state) {
    case TITLE: draw_title(); break;
    case PLAY: case DYING:
        draw_moth();
        draw_hud();
        if (banner_ms > 0 && foes_unlocked > 0) {
            const Foe &f = FOES[foes_unlocked - 1];
            char buf[32];
            snprintf(buf, sizeof buf, "NEW: %s", f.name);
            text_center_shadow(buf, 30, E32_RGB(255, 120, 120), E32_RGB(60, 10, 20), 3);
            text_center(f.hint, 58, E32_WHITE, 1);
        }
        break;
    case PAUSED:
        draw_moth();
        draw_hud();
        panel(W / 2 - 90, H / 2 - 30, 180, 60);
        text_center("PAUSED", H / 2 - 18, E32_WHITE, 3);
        text_center("B/X OR ESC: MENU", H / 2 + 12, E32_GRAY, 1);
        break;
    case GAME_OVER: draw_hud(); draw_game_over(); break;
    }
}

void app_frame(uint32_t dt_ms) {
    if (dt_ms > 50) dt_ms = 50;  // keep physics stable through hitches
    const float dt = dt_ms / 1000.0f;
    const uint32_t held = e32_buttons(), pressed = e32_buttons_pressed();
    int tx = 0, ty = 0;
    const bool touching = e32_touch(&tx, &ty);
    const bool tapped = !touching && touch_was;  // released this frame
    state_ms += dt_ms;
    if (state != PAUSED) anim_ms += dt_ms;  // a paused screen is static (and cheap)
    sfx_update(dt_ms);

    switch (state) {
    case TITLE:
        scroll_cave(40 * dt);
        if ((pressed & (E32_BTN_START | E32_BTN_A)) || tapped) new_game();
        break;
    case PLAY:
        update_play(dt, held, pressed, touching, tx, ty);
        if (state == PLAY && (pressed & E32_BTN_START)) { set_state(PAUSED); sfx(SFX_PAUSE); }
        break;
    case PAUSED:
        if (pressed & (E32_BTN_MENU | E32_BTN_B)) go_title();
        else if ((pressed & (E32_BTN_START | E32_BTN_A)) || tapped) { set_state(PLAY); sfx(SFX_PAUSE); }
        break;
    case DYING:
        my += 120 * dt;  // tumble down
        scroll_cave(speed * 0.3f * dt);
        if (state_ms > 1300) {
            if (lives > 0) { respawn_moth(); set_state(PLAY); }
            else {
                new_record = score > best_at_start;
                if (score > hiscore) { hiscore = score; save_hiscore(); }
                sfx(SFX_OVER);
                e32_log("arcade: game over score=%u hi=%u", (unsigned)score, (unsigned)hiscore);
                set_state(GAME_OVER);
            }
        }
        break;
    case GAME_OVER:
        scroll_cave(20 * dt);
        if (state_ms > 1000 && (pressed & (E32_BTN_MENU | E32_BTN_B))) go_title();
        else if (state_ms > 1000 && ((pressed & (E32_BTN_START | E32_BTN_A)) || tapped)) new_game();
        break;
    }
    touch_was = touching;
    draw();
}
