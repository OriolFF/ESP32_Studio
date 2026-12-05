// REGOLITH RESCUE - a 3D lunar rescue lander for e32 (built for the Arduino UNO Q).
//
// Survey crews are stranded across three hostile moons and their oxygen is running out.
// Fly a lander over a fully 3D, deformable surface: tilt to steer, burn to climb, and touch
// down softly on their pads so they can walk aboard (up to four, and every passenger makes
// the lander heavier). Bring them home to base, where the ship also refuels and repairs.
// Meteor storms carve fresh craters into the ground while you fly, ice geysers on KRYOS
// throw you off course, and the basins of PYRE are lava. Landing too fast, too tilted or on
// a slope wrecks the lander (the crew escape in a pod and wait again).
//
// Controls: d-pad / stick = tilt (steer), A = main engine, B = descent brake (holds a safe
//           sink rate), L/R = turn, X = flight assist on/off, Y = camera, SELECT = render
//           style (PHOSPHOR / VECTOR / SOLID), START = start / pause.
// Keyboard: arrows, Z = engine, X = brake, Q/W = turn, A = assist, S = camera, Shift, Enter.
// ESP32 / ESP32-S3 (boards without a framebuffer) build the LITE renderer (see gfx.h): a
// vector-only scene on a coarser 64x64 world, fewer particles, shorter sounds, and a HUD
// that fits 480x320 down to 320x170. Boards without a d-pad (T-Display-S3: two buttons) fly
// in GUIDED mode: the flight computer steers to the chosen pad, you work the engine (A),
// tap B for the next pad, hold B for the descent brake. Touching the screen also switches
// to guided mode (engine while touching), so the FNK0114S plays without a gamepad.
// Build flags: -DRR_AUTOPLAY (the autopilot plays real games, for tests), -DRR_SEED=n, -DRR_DEBUG_PILOT,
//              -DRR_LEVEL=n (start moon), -DRR_MODE=n (render style).
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "e32.h"
#include "game.h"

// ---------------------------------------------------------------- moons
const MoonDef g_moons[3] = {
    {"SELENE", 3.0f, 3, 11.0f, 0, false, 34.0f, 55, 0.25f,
     E32_RGB(190, 190, 205), E32_RGB(80, 230, 255), E32_RGB(8, 10, 18), E32_RGB(24, 34, 70), E32_RGB(90, 220, 255),
     E32_RGB(60, 120, 230), E32_RGB(225, 240, 255), false},
    {"KRYOS", 2.4f, 4, 9.0f, 5, false, 26.0f, 40, 0.3f,
     E32_RGB(170, 215, 245), E32_RGB(225, 250, 255), E32_RGB(8, 16, 28), E32_RGB(30, 56, 96), E32_RGB(160, 240, 255),
     E32_RGB(200, 160, 100), E32_RGB(250, 225, 170), true},
    {"PYRE", 4.0f, 4, 7.5f, 0, true, 40.0f, 35, 0.45f,
     E32_RGB(160, 105, 90), E32_RGB(255, 150, 60), E32_RGB(20, 8, 5), E32_RGB(80, 24, 12), E32_RGB(255, 190, 80),
     E32_RGB(255, 100, 40), E32_RGB(255, 215, 120), false},
};
MoonDef g_md;
int g_level;
Ship g_ship;
Meteor g_met[MAX_METEOR];
float g_time;
bool g_demo;
int g_walkers_to_ship;

float wrap_pi(float a) {
    while (a > PI_F) a -= 2 * PI_F;
    while (a < -PI_F) a += 2 * PI_F;
    return a;
}
float frand(void) { return (e32_random() >> 8) / 16777216.0f; }
float frand2(void) { return frand() * 2 - 1; }
float ship_mass(void) { return 1.0f + 0.12f * g_ship.crew; }
int pad_base(void) {
    for (int i = 0; i < g_npad; i++) if (g_pad[i].type == PAD_BASE) return i;
    return 0;
}

// ---------------------------------------------------------------- game state
enum { GS_TITLE, GS_PLAY, GS_PAUSE, GS_GAMEOVER };
static int s_state;
static float s_stateT, s_levelT;
static int s_hi, s_lives, s_score, s_next_life;
static int s_total, s_rescued, s_lost;
static float s_clearT;  // >= 0 while the "moon secured" banner shows
static float s_metT;
static float s_msg_t, s_mode_t;
static char s_msg[48], s_msg2[48];
static uint32_t s_seed_base;
static float s_boardT;
static V3 s_wreck;
static float s_flash;
static Input s_in;
static int s_cammode;
static uint32_t s_prof_us, s_prof_n;
static int s_landings, s_crashes, s_meteors_hit;
static float s_lowfuel_beep;
static bool s_guided;      // the flight computer steers, the pilot works the engine
static int s_guide;        // guided mode: chosen pad, -1 = the planner's suggestion
static float s_bHeld;      // guided mode: how long B has been held
static bool s_big;         // full-size HUD (480x320); compact below that
static float s_airT; // seconds since the last take-off

static uint16_t C_HUD, C_HUD_DIM, C_WARN, C_OK, C_GOLD, C_SILVER, C_CREW, C_SUIT;

// ---------------------------------------------------------------- effects
enum { P_FLAME, P_DUST, P_SPARK, P_ICE };
#if GFX_LITE
#define MAX_PART 110
#else
#define MAX_PART 900
#endif
struct Part { V3 p, v; float life, max; uint16_t c0, c1; uint8_t kind, size; };
#if GFX_LITE
static Part *s_part; // heap, see app_init
#else
static Part s_part[MAX_PART];
#endif
static int s_part_next;
#if GFX_LITE
#define MAX_DEBRIS 14
#else
#define MAX_DEBRIS 40
#endif
struct Debris { bool live; V3 p, v; float a[3], w[3], life, scale; const Mesh *m; uint16_t col; };
static Debris s_debris[MAX_DEBRIS];
#define MAX_RING 10
struct Ring { bool live; float x, z, r, speed, life, max; uint16_t col; };
static Ring s_ring[MAX_RING];
#define MAX_WALK 8
struct Walker { bool live, toShip; V3 a, b; float t, T; int pad; };
static Walker s_walk[MAX_WALK];
#if GFX_LITE
#define NSTAR 36
#else
#define NSTAR 150
#endif
static V3 s_star[NSTAR];
static uint8_t s_star_b[NSTAR];
static float s_shake;
// mission briefing flyover at the start of each moon: overview, every crew pad, then home
#define STOP_OVERVIEW (-1)
static float s_introT = -1;      // >= 0 while the briefing plays
static int s_stops[MAX_PAD + 1], s_nstops, s_stop;
static float s_stopT;
static V3 s_look;
static V3 s_campos;
static float s_camyaw;
static bool s_camsnap = true;

// ---------------------------------------------------------------- sound
#if GFX_LITE
#define SND_RATE 11025
#define SND_THRUST 1700
#define SND_BOOM 4500
#define SND_IMPACT 5200
static uint8_t *s_snd_thrust, *s_snd_boom, *s_snd_impact; // heap, see app_init
#else
#define SND_RATE 22050
#define SND_THRUST 3300
#define SND_BOOM 16000
#define SND_IMPACT 20000
static uint8_t s_snd_thrust[SND_THRUST], s_snd_boom[SND_BOOM], s_snd_impact[SND_IMPACT];
#endif
static uint32_t s_lcg = 777;
static int noise8(void) { s_lcg = s_lcg * 1103515245u + 12345u; return (int)((s_lcg >> 16) & 255) - 128; }

static void gen_sounds(void) {
    float lp = 0, lp2 = 0;
    for (int i = 0; i < (int)SND_THRUST; i++) { // rumble, loops seamlessly enough
        lp += (noise8() - lp) * 0.18f;
        lp2 += (lp - lp2) * 0.35f;
        s_snd_thrust[i] = (uint8_t)clampf(128 + lp2 * 2.2f, 0, 255);
    }
    lp = lp2 = 0;
    for (int i = 0; i < (int)SND_BOOM; i++) {
        float t = i / (float)SND_RATE;
        lp += (noise8() - lp) * 0.14f;
        lp2 += (lp - lp2) * 0.3f;
        float env = (t < 0.008f ? t / 0.008f : 1.0f) * expf(-t * 4.0f);
        s_snd_boom[i] = (uint8_t)clampf(128 + lp2 * 3.4f * env, 0, 255);
    }
    lp = lp2 = 0;
    float ph = 0;
    for (int i = 0; i < (int)SND_IMPACT; i++) { // deeper thud with a falling whistle in front
        float t = i / (float)SND_RATE;
        lp += (noise8() - lp) * 0.07f;
        lp2 += (lp - lp2) * 0.2f;
        float env = expf(-t * 3.0f);
        ph += (900 * expf(-t * 9) + 40) / (float)SND_RATE;
        float whistle = t < 0.12f ? sinf(ph * 2 * PI_F) * 40 * (1 - t / 0.12f) : 0;
        s_snd_impact[i] = (uint8_t)clampf(128 + lp2 * 4.5f * env + whistle, 0, 255);
    }
}

enum { SFX_BOOM, SFX_IMPACT, SFX_THUNK, SFX_BOARD, SFX_DELIVER, SFX_WARN, SFX_ALARM, SFX_CLEAR, SFX_PERFECT };
static void sfx(int id) {
    if (s_state == GS_TITLE && id != SFX_BOOM && id != SFX_IMPACT) return; // quiet attract mode
    switch (id) {
    case SFX_BOOM: e32_play_samples(s_snd_boom, SND_BOOM, SND_RATE); break;
    case SFX_IMPACT: e32_play_samples(s_snd_impact, SND_IMPACT, SND_RATE); break;
    case SFX_THUNK: e32_tone(85, 110); break;
    case SFX_BOARD: e32_tone(1320, 50); break;
    case SFX_DELIVER: e32_tone(990, 120); break;
    case SFX_WARN: e32_tone(520, 90); break;
    case SFX_ALARM: e32_tone(260, 300); break;
    case SFX_CLEAR: e32_tone(784, 400); break;
    case SFX_PERFECT: e32_tone(1568, 160); break;
    }
}

// ---------------------------------------------------------------- meshes
static Mesh m_desc, m_cabin, m_nozzle, m_dome, m_tank, m_tower, m_rock, m_panel;

static void build_meshes(void) {
    Mesh *m;
    m = &m_desc; mesh_begin(m); mesh_frustum(m, -1.0f, 1.0f, -1.0f, 1.0f, -0.55f, -1.15f, 1.15f, -1.15f, 1.15f, 0.45f); mesh_end(m);
    m = &m_cabin; mesh_begin(m); mesh_frustum(m, -0.85f, 0.85f, -0.9f, 0.7f, 0.45f, -0.6f, 0.6f, -0.6f, 0.3f, 1.5f); mesh_end(m);
    m = &m_nozzle; mesh_begin(m); mesh_frustum(m, -0.48f, 0.48f, -0.48f, 0.48f, -0.98f, -0.25f, 0.25f, -0.25f, 0.25f, -0.55f); mesh_end(m);
    // dome: three octagon rings and an apex (unit radius, height ~1.05)
    m = &m_dome; mesh_begin(m);
    {
        const float rr[3] = {1.0f, 0.88f, 0.5f}, yy[3] = {0.0f, 0.55f, 0.92f};
        int ring[3][8];
        for (int k = 0; k < 3; k++)
            for (int i = 0; i < 8; i++) {
                float a = i * PI_F / 4 + PI_F / 8;
                ring[k][i] = mesh_v(m, sinf(a) * rr[k], yy[k], cosf(a) * rr[k]);
            }
        int apex = mesh_v(m, 0, 1.05f, 0);
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < 8; i++) mesh_f4(m, ring[k][i], ring[k][(i + 1) % 8], ring[k + 1][(i + 1) % 8], ring[k + 1][i]);
        for (int i = 0; i < 8; i++) mesh_f3(m, ring[2][i], ring[2][(i + 1) % 8], apex);
    }
    mesh_end(m);
    m = &m_tank; mesh_begin(m); mesh_frustum(m, -1, 1, -1, 1, 0, -1, 1, -1, 1, 3.2f); mesh_end(m);
    m = &m_tower; mesh_begin(m); mesh_frustum(m, -0.7f, 0.7f, -0.7f, 0.7f, 0, -0.25f, 0.25f, -0.25f, 0.25f, 11); mesh_end(m);
    m = &m_rock; mesh_begin(m);
    {
        int t = mesh_v(m, 0.1f, 1, 0), b = mesh_v(m, -0.1f, -0.9f, 0.1f);
        int r0 = mesh_v(m, 1, 0.1f, 0), r1 = mesh_v(m, 0, -0.1f, 0.9f), r2 = mesh_v(m, -0.8f, 0.2f, 0), r3 = mesh_v(m, 0, 0, -1.1f);
        int r[4] = {r0, r1, r2, r3};
        for (int i = 0; i < 4; i++) { mesh_f3(m, r[i], r[(i + 1) % 4], t); mesh_f3(m, r[(i + 1) % 4], r[i], b); }
    }
    mesh_end(m);
    m = &m_panel; mesh_begin(m); mesh_frustum(m, -0.6f, 0.6f, -0.08f, 0.08f, -0.4f, -0.6f, 0.6f, -0.08f, 0.08f, 0.4f); mesh_end(m);
}

// ---------------------------------------------------------------- effects
static void part(V3 p, V3 v, float life, uint16_t c0, uint16_t c1, int kind, int size) {
    Part &q = s_part[s_part_next];
    s_part_next = (s_part_next + 1) % MAX_PART;
    q.p = p; q.v = v; q.life = q.max = life; q.c0 = c0; q.c1 = c1; q.kind = (uint8_t)kind; q.size = (uint8_t)size;
}

static void debris(V3 p, V3 v, const Mesh *m, float scale, uint16_t col, float life) {
    for (int i = 0; i < MAX_DEBRIS; i++) {
        Debris &d = s_debris[i];
        if (d.live) continue;
        d.live = true; d.p = p; d.v = v; d.m = m; d.scale = scale; d.col = col; d.life = life;
        for (int k = 0; k < 3; k++) { d.a[k] = frand() * 6; d.w[k] = frand2() * 8; }
        return;
    }
}

static void ring(float x, float z, float speed, float life, uint16_t col) {
    for (int i = 0; i < MAX_RING; i++) {
        if (s_ring[i].live) continue;
        Ring &r = s_ring[i];
        r.live = true; r.x = x; r.z = z; r.r = 1; r.speed = speed; r.life = r.max = life; r.col = col;
        return;
    }
}

static void dust_burst(V3 at, int n, float speed) {
    uint16_t c0 = mixc(g_md.face, E32_WHITE, 60), c1 = shade(g_md.face, 90);
    for (int i = 0; i < n; i++) {
        float a = frand() * 2 * PI_F, s = speed * (0.4f + 0.6f * frand());
        part(at + v3(0, 0.2f, 0), v3(sinf(a) * s, 1 + frand() * speed * 0.35f, cosf(a) * s), 0.8f + frand() * 1.2f, c0, c1, P_DUST, 1 + (frand() < 0.3f));
    }
}

static void explode(V3 p, float size) {
    uint16_t w = rgb(255, 250, 220), o = rgb(255, 140, 30), r = rgb(170, 30, 10);
    int n = (int)(70 * size);
    for (int i = 0; i < n; i++) {
        V3 d = vnorm(v3(frand2(), frand() * 1.2f + 0.1f, frand2()));
        float s = (6 + frand() * 26) * size;
        part(p, d * s, 0.5f + frand() * 1.2f, frand() < 0.4f ? w : o, r, P_SPARK, 1 + (frand() < 0.35f));
    }
    dust_burst(v3(p.x, terrain_h(p.x, p.z), p.z), (int)(60 * size), 16 * size);
    ring(p.x, p.z, 30 * size, 0.9f, o);
}

static void message(const char *a, const char *b, float t) {
    snprintf(s_msg, sizeof s_msg, "%s", a);
    snprintf(s_msg2, sizeof s_msg2, "%s", b ? b : "");
    s_msg_t = t;
}

static void add_score(int pts) {
    if (g_demo) return;
    s_score += pts;
    while (s_score >= s_next_life) {
        s_lives++;
        s_next_life += 25000;
        message("EXTRA LANDER", NULL, 2.0f);
    }
}

// ---------------------------------------------------------------- level flow
static void spawn_ship(void) {
    Ship &s = g_ship;
    const Pad &b = g_pad[pad_base()];
    memset(&s, 0, sizeof s);
    s.alive = true;
    s.landed = true;
    s.pad = pad_base();
    s.p = v3(b.x, b.y + LEG_H, b.z);
    s.yaw = wrap_pi(b.domeYaw + PI_F); // dome behind us
    s.fuel = 100;
    s.hull = 100;
    s.landT = 5;
    s.assist = true;
    s_boardT = 0;
}

static float stop_len(int i) { return s_stops[i] == STOP_OVERVIEW ? 3.4f : 3.0f; }

static void intro_begin(void) {
    // overview first, then the crew pads as a nearest-neighbour tour from base, then base
    s_nstops = 0;
    s_stops[s_nstops++] = STOP_OVERVIEW;
    int base = pad_base();
    bool used[MAX_PAD] = {false};
    float x = g_pad[base].x, z = g_pad[base].z;
    for (;;) {
        int best = -1;
        float bd = 1e9f;
        for (int i = 0; i < g_npad; i++) {
            if (used[i] || g_pad[i].type != PAD_CREW) continue;
            float d = dist2d(x, z, g_pad[i].x, g_pad[i].z);
            if (d < bd) { bd = d; best = i; }
        }
        if (best < 0) break;
        used[best] = true;
        s_stops[s_nstops++] = best;
        x = g_pad[best].x;
        z = g_pad[best].z;
    }
    s_stops[s_nstops++] = base;
    s_stop = 0;
    s_stopT = 0;
    s_introT = 0;
    s_msg_t = 0;
    s_camsnap = true;
}

static void intro_end(void) {
    s_introT = -1;
    // hand over to the chase camera from wherever the flyover is now (it swoops in)
    s_camyaw = atan2f(s_look.x - s_campos.x, s_look.z - s_campos.z);
    char a[40];
    snprintf(a, sizeof a, "RESCUE %d CREW", s_total);
    message(a, "GOOD LUCK", 2.0f);
}

static void intro_update(float dt, uint32_t pressed) {
    s_introT += dt;
    s_stopT += dt;
    if (pressed & (E32_BTN_A | E32_BTN_START)) { intro_end(); return; }
    if (s_stopT > stop_len(s_stop)) {
        s_stopT = 0;
        if (++s_stop >= s_nstops) intro_end();
    }
}

static void start_level(int lvl) {
    g_level = lvl;
    g_md = g_moons[lvl % 3];
    int cycle = lvl / 3;
    g_md.grav *= 1.0f + 0.12f * cycle;
    g_md.meteorGap /= 1.0f + 0.35f * cycle;
    g_md.pads = g_md.pads + cycle > 7 ? 7 : g_md.pads + cycle;
    world_generate(lvl, s_seed_base + (uint32_t)lvl * 7919u);
    g_fog_col = g_md.fog;
    terrain_colors_dirty();
    memset(g_met, 0, sizeof g_met);
    memset(s_debris, 0, sizeof s_debris);
    memset(s_ring, 0, sizeof s_ring);
    memset(s_walk, 0, sizeof s_walk);
    for (int i = 0; i < MAX_PART; i++) s_part[i].life = 0;
    g_walkers_to_ship = 0;
    s_total = 0;
    for (int i = 0; i < g_npad; i++) s_total += g_pad[i].crew;
    s_rescued = s_lost = 0;
    s_clearT = -1;
    s_metT = 9;
    s_levelT = 0;
    s_guide = -1;
    spawn_ship();
    char a[40], b[40];
    snprintf(a, sizeof a, "MOON %d: %s", lvl + 1, g_md.name);
    snprintf(b, sizeof b, "%d CREW STRANDED", s_total);
    message(a, b, 3.5f);
    if (!g_demo) intro_begin();
    e32_log("t=%.1f level %d %s: grav %.2f, %d pads, %d crew, lava %s, vents %d", g_time, lvl + 1, g_md.name, g_md.grav,
            g_npad - 1, s_total, g_md.lava ? "yes" : "no", g_nvent);
}

static void new_game(bool demo) {
    g_demo = demo;
    s_score = 0;
    s_lives = demo ? 99 : 3;
    s_next_life = 25000;
    s_seed_base = e32_random();
#ifdef RR_LEVEL
    start_level(RR_LEVEL);
#else
    start_level(demo ? (int)(e32_random() % 3) : 0);
#endif
}

// ---------------------------------------------------------------- ship events
static void cancel_walkers_to_ship(void) {
    for (int i = 0; i < MAX_WALK; i++) {
        Walker &w = s_walk[i];
        if (w.live && w.toShip) { w.live = false; g_pad[w.pad].crew++; }
    }
    g_walkers_to_ship = 0;
}

static void ship_crash(const char *why) {
    Ship &s = g_ship;
    if (!s.alive) return;
    s.alive = false;
    s.deadT = 0;
    s.landed = false;
    s_wreck = s.p;
    s_crashes++;
    explode(s.p, 1.6f);
    debris(s.p + v3(0, 1, 0), v3(frand2() * 6, 9 + frand() * 5, frand2() * 6), &m_cabin, 0.9f, C_SILVER, 4);
    for (int i = 0; i < 6; i++)
        debris(s.p, v3(frand2() * 12, 5 + frand() * 10, frand2() * 12), i < 3 ? &m_panel : &m_rock, 0.6f + frand() * 0.5f, C_GOLD, 3 + frand() * 2);
    s_flash = 1;
    s_shake = 1.2f;
    sfx(SFX_BOOM);
    // the crew ride an escape pod back to where they were found
    for (int i = 0; i < s.crew; i++) if (!g_pad[s.crewFrom[i]].lost) g_pad[s.crewFrom[i]].crew++;
    cancel_walkers_to_ship();
    if (!g_demo) s_lives--;
    message(why, s.crew > 0 ? "CREW ESCAPED IN POD" : (s_lives > 0 ? "" : "NO LANDERS LEFT"), 3.0f);
    e32_log("t=%.1f CRASH: %s (vy %.1f hs %.1f fuel %.0f hull %.0f crew %d) lives=%d", g_time, why, s.v.y,
            sqrtf(s.v.x * s.v.x + s.v.z * s.v.z), s.fuel, s.hull, s.crew, s_lives);
    s.crew = 0;
}

static const V3 kFeet[4] = {{1.65f, -LEG_H, 1.65f}, {-1.65f, -LEG_H, 1.65f}, {1.65f, -LEG_H, -1.65f}, {-1.65f, -LEG_H, -1.65f}};
static const V3 kHull[6] = {{0, -0.98f, 0}, {1.15f, 0.45f, 1.15f}, {-1.15f, 0.45f, 1.15f}, {1.15f, 0.45f, -1.15f}, {-1.15f, 0.45f, -1.15f}, {0, 1.5f, 0}};

// lowest foot exactly on the ground; false if nothing holds the ship up any more
static bool settle(Ship &s) {
    Mat3 R = mat_ypr(s.yaw, s.pitch, s.roll);
    float best = -1e9f;
    for (int i = 0; i < 4; i++) {
        V3 w = s.p + mat_mul(R, kFeet[i]);
        float pen = terrain_h(w.x, w.z) - w.y;
        if (pen > best) best = pen;
    }
    if (best < -0.35f) return false;
    s.p.y += best;
    return true;
}

static void ship_land(float vy, float hs) {
    Ship &s = g_ship;
    s.landed = true;
    s.landT = 0;
    s.v = v3(0, 0, 0);
    s.pad = -1;
    s_landings++;
    for (int i = 0; i < g_npad; i++)
        if (dist2d(s.p.x, s.p.z, g_pad[i].x, g_pad[i].z) < g_pad[i].r - 0.5f) s.pad = i;
    sfx(SFX_THUNK);
    dust_burst(v3(s.p.x, s.p.y - LEG_H, s.p.z), 30, 6);
    const char *q = "TOUCHDOWN";
    if (s.pad >= 0 && s_airT > 2.0f) {
        float d = dist2d(s.p.x, s.p.z, g_pad[s.pad].x, g_pad[s.pad].z);
        if (vy < 1.6f && d < 2.0f) { q = "PERFECT LANDING"; add_score(300); sfx(SFX_PERFECT); }
        else if (vy < 3.0f) { q = "GOOD LANDING"; add_score(150); }
        else { q = "ROUGH LANDING"; add_score(25); }
        message(q, NULL, 1.6f);
    }
    s_boardT = 0.6f;
    s_airT = 0;
    e32_log("t=%.1f land pad=%d vy=%.2f hs=%.2f %s fuel=%.0f", g_time, s.pad, vy, hs, q, s.fuel);
}

// ---------------------------------------------------------------- the lander
static void ship_update(float dt) {
    Ship &s = g_ship;
    if (!s.alive) return;
    s.hitT += dt;
    s.landT += dt;
    float g = g_md.grav, mass = ship_mass();
    float want = s.fuel > 0 ? clampf(s_in.thr, 0, 1) : 0;
    s.thr = approach(s.thr, want, 5.0f * dt);
    if (s.fuel <= 0) s.thr = 0;
    s.fuel = fmaxf(0.0f, s.fuel - s.thr * FUEL_RATE * mass * dt);
    float acc = s.thr * THRUST / mass;

    if (s.landed) {
        V3 n = terrain_normal(s.p.x, s.p.z);
        float lp, lr;
        tilt_for_accel(n.x, n.y, n.z, s.yaw, 1.0f, &lp, &lr);
        s.pitch = approach(s.pitch, lp, 3 * dt);
        s.roll = approach(s.roll, lr, 3 * dt);
        Mat3 R = mat_ypr(s.yaw, s.pitch, s.roll);
        V3 up = mat_mul(R, v3(0, 1, 0));
        if (acc * up.y > g * 1.03f && s.landT > 0.3f) {
            s.landed = false;
            s.pad = -1;
            s.v = v3(0, 0.4f, 0);
            cancel_walkers_to_ship();
        } else {
            s.v = v3(0, 0, 0);
            s.alt = 0;
            if (!settle(s)) s.landed = false; // the ground fell away (crater)
            return;
        }
    }

    s.pitch = approach(s.pitch, clampf(s_in.pitch, -MAX_TILT, MAX_TILT), 2.4f * dt);
    s.roll = approach(s.roll, clampf(s_in.roll, -MAX_TILT, MAX_TILT), 2.4f * dt);
    s.yaw = wrap_pi(s.yaw + s_in.yaw * dt);
    Mat3 R = mat_ypr(s.yaw, s.pitch, s.roll);
    V3 up = mat_mul(R, v3(0, 1, 0));
    s.v = s.v + up * (acc * dt);
    s.v.y -= g * dt;
    const float edge = 22;
    if (s.p.x < edge) s.v.x += (edge - s.p.x) * 0.8f * dt;
    if (s.p.z < edge) s.v.z += (edge - s.p.z) * 0.8f * dt;
    if (s.p.x > TSIZE - edge) s.v.x -= (s.p.x - (TSIZE - edge)) * 0.8f * dt;
    if (s.p.z > TSIZE - edge) s.v.z -= (s.p.z - (TSIZE - edge)) * 0.8f * dt;
    s.p = s.p + s.v * dt;
    s.alt = s.p.y - LEG_H - terrain_h(s.p.x, s.p.z);

    // contact: feet first (a landing), then the hull (always a crash)
    float maxpen = -1e9f;
    bool lava = false;
    for (int i = 0; i < 4; i++) {
        V3 w = s.p + mat_mul(R, kFeet[i]);
        float pen = terrain_h(w.x, w.z) - w.y;
        if (pen > maxpen) maxpen = pen;
        if (pen > -0.05f && terrain_is_lava(w.x, w.z)) lava = true;
    }
    for (int i = 0; i < 6; i++) {
        V3 w = s.p + mat_mul(R, kHull[i]);
        if (terrain_h(w.x, w.z) > w.y) { ship_crash("CRASHED"); return; }
    }
    s_airT += dt;
    if (maxpen > 0 && s.v.y > 0.05f) { // still climbing away from the ground
        s.p.y += maxpen;
    } else if (maxpen > 0) {
        float vy = -s.v.y, hs = sqrtf(s.v.x * s.v.x + s.v.z * s.v.z);
        float tilt = acosf(clampf(up.y, -1, 1));
        float slope = acosf(clampf(terrain_normal(s.p.x, s.p.z).y, -1, 1));
        if (lava) ship_crash("MELTED IN LAVA");
        else if (vy > SAFE_VY) ship_crash("CRASHED: TOO FAST");
        else if (hs > SAFE_HS) ship_crash("CRASHED: SIDEWAYS");
        else if (tilt > MAX_LAND_TILT) ship_crash("TIPPED OVER");
        else if (slope > MAX_SLOPE) ship_crash("TOO STEEP: TOPPLED");
        else {
            s.p.y += maxpen;
            ship_land(vy, hs);
        }
    }
}

// ---------------------------------------------------------------- rescue logic
static V3 dome_door(const Pad &p) {
    float dx = p.domeX - p.x, dz = p.domeZ - p.z, l = sqrtf(dx * dx + dz * dz);
    float sc = p.type == PAD_BASE ? 6.0f : 3.0f;
    float x = p.domeX - dx / l * (sc + 0.4f), z = p.domeZ - dz / l * (sc + 0.4f);
    return v3(x, terrain_h(x, z), z);
}
static V3 ship_ladder(const Pad &p) {
    const Ship &s = g_ship;
    float dx = p.domeX - s.p.x, dz = p.domeZ - s.p.z, l = fmaxf(0.1f, sqrtf(dx * dx + dz * dz));
    float x = s.p.x + dx / l * 1.8f, z = s.p.z + dz / l * 1.8f;
    return v3(x, terrain_h(x, z), z);
}

static void start_walker(bool toShip, int pad) {
    for (int i = 0; i < MAX_WALK; i++) {
        Walker &w = s_walk[i];
        if (w.live) continue;
        const Pad &p = g_pad[pad];
        w.live = true;
        w.toShip = toShip;
        w.pad = pad;
        w.a = toShip ? dome_door(p) : ship_ladder(p);
        w.b = toShip ? ship_ladder(p) : dome_door(p);
        w.t = 0;
        w.T = fmaxf(1.0f, dist2d(w.a.x, w.a.z, w.b.x, w.b.z) / 3.0f);
        if (toShip) g_walkers_to_ship++;
        return;
    }
}

static void rescue_update(float dt) {
    Ship &s = g_ship;
    // oxygen
    for (int i = 0; i < g_npad; i++) {
        Pad &p = g_pad[i];
        if (p.type != PAD_CREW || p.crew <= 0 || p.lost) continue;
        p.o2 -= dt;
        if (p.o2 <= 0) {
            p.o2 = 0;
            p.lost = true;
            s_lost += p.crew;
            char a[40];
            snprintf(a, sizeof a, "%d CREW LOST AT PAD %d", p.crew, i);
            message(a, "OXYGEN DEPLETED", 3.0f);
            sfx(SFX_ALARM);
            e32_log("t=%.1f pad %d out of oxygen, %d crew lost", g_time, i, p.crew);
            p.crew = 0;
        }
    }
    // boarding / unloading / servicing
    if (s.alive && s.landed && s.pad >= 0 && s.landT > 0.6f) {
        Pad &p = g_pad[s.pad];
        s_boardT -= dt;
        if (p.type == PAD_CREW && p.crew > 0 && !p.lost && s.crew + g_walkers_to_ship < CABIN && s_boardT <= 0) {
            p.crew--;
            start_walker(true, s.pad);
            s_boardT = 0.8f;
        }
        if (p.type == PAD_CREW && p.crew > 0 && s.crew + g_walkers_to_ship >= CABIN && s_boardT <= 0 && s_msg_t <= 0)
            message("CABIN FULL", "RETURN TO BASE", 1.5f);
        if (p.type == PAD_BASE) {
            if (s.crew > 0 && s_boardT <= 0) {
                s.crew--;
                start_walker(false, s.pad);
                s_boardT = 0.6f;
            }
            s.fuel = fminf(100.0f, s.fuel + 25 * dt);
            s.hull = fminf(100.0f, s.hull + 20 * dt);
        }
    }
    // walkers
    for (int i = 0; i < MAX_WALK; i++) {
        Walker &w = s_walk[i];
        if (!w.live) continue;
        if (w.toShip && (!s.alive || !s.landed || s.pad != w.pad)) { // the ship left: walk home
            w.live = false;
            g_pad[w.pad].crew++;
            g_walkers_to_ship--;
            continue;
        }
        w.t += dt;
        if (w.t < w.T) continue;
        w.live = false;
        if (w.toShip) {
            g_walkers_to_ship--;
            if (s.crew < CABIN) s.crewFrom[s.crew++] = w.pad;
            sfx(SFX_BOARD);
            add_score(100);
        } else {
            s_rescued++;
            add_score(500 * (g_level + 1));
            sfx(SFX_DELIVER);
            char a[40];
            snprintf(a, sizeof a, "RESCUED %d/%d", s_rescued, s_total);
            message(a, NULL, 1.4f);
            e32_log("t=%.1f crew delivered: %d/%d (lost %d) score=%d", g_time, s_rescued, s_total, s_lost, s_score);
        }
    }
    // level done?
    if (s_clearT < 0) {
        int left = s.crew + g_walkers_to_ship;
        for (int i = 0; i < g_npad; i++) left += g_pad[i].crew;
        for (int i = 0; i < MAX_WALK; i++) if (s_walk[i].live) left++;
        if (left == 0) {
            s_clearT = 0;
            int bonus = s.alive ? (int)(s.fuel * 10 + s.hull * 5) : 0;
            bonus += s_lost == 0 ? 2000 * (g_level + 1) : 0;
            add_score(bonus);
            char a[40];
            snprintf(a, sizeof a, "BONUS %d", bonus);
            message(s_lost == 0 ? "MOON SECURED" : "MOON EVACUATED", a, 4.5f);
            sfx(SFX_CLEAR);
            e32_log("t=%.1f level %d clear: rescued %d lost %d bonus %d score %d (level time %.0f s)", g_time, g_level + 1,
                    s_rescued, s_lost, bonus, s_score, s_levelT);
        }
    }
}

// ---------------------------------------------------------------- hazards
static void spawn_meteor(void) {
    int slot = -1;
    for (int i = 0; i < MAX_METEOR; i++) if (!g_met[i].live) { slot = i; break; }
    if (slot < 0) return;
    const Ship &s = g_ship;
    V3 focus = s.alive ? s.p : s_wreck;
    float tx = 0, tz = 0;
    bool ok = false;
    for (int tries = 0; tries < 10 && !ok; tries++) {
        if (frand() < 0.55f) {
            tx = focus.x + s.v.x * 3 + frand2() * 26;
            tz = focus.z + s.v.z * 3 + frand2() * 26;
        } else {
            float a = frand() * 2 * PI_F, d = 20 + frand() * 140;
            tx = focus.x + sinf(a) * d;
            tz = focus.z + cosf(a) * d;
        }
        tx = clampf(tx, 30, TSIZE - 30);
        tz = clampf(tz, 30, TSIZE - 30);
        ok = true;
        for (int p = 0; p < g_npad; p++) {
            if (dist2d(tx, tz, g_pad[p].x, g_pad[p].z) < (GFX_LITE ? 32 : 24)) ok = false;
            if (dist2d(tx, tz, g_pad[p].domeX, g_pad[p].domeZ) < 16) ok = false;
        }
    }
    if (!ok) return;
    Meteor &m = g_met[slot];
    m.live = true;
    m.tx = tx;
    m.tz = tz;
    m.ty = terrain_h(tx, tz);
    m.r = 4.5f + frand() * 3.5f + floorf(g_level / 3.0f); // bigger rocks each cycle
    m.t = 3.4f;
    float a = frand() * 2 * PI_F;
    V3 dir = vnorm(v3(sinf(a) * 0.75f, 1, cosf(a) * 0.75f));
    float speed = 80;
    m.p = v3(tx, m.ty, tz) + dir * (m.t * speed);
    m.v = dir * -speed;
    m.spin = frand() * 6;
    if (s.alive && dist2d(s.p.x, s.p.z, tx, tz) < 60) sfx(SFX_WARN);
}

static void meteor_impact(Meteor &m) {
    m.live = false;
    V3 c = v3(m.tx, terrain_h(m.tx, m.tz), m.tz);
    terrain_crater(m.tx, m.tz, m.r, m.r * 0.42f);
    minimap_build();
    for (int i = 0; i < g_nvent; i++)
        if (dist2d(g_vent[i].x, g_vent[i].z, m.tx, m.tz) < m.r * 2) g_vent[i].y = terrain_h(g_vent[i].x, g_vent[i].z);
    explode(c + v3(0, 0.5f, 0), 1.1f);
    dust_burst(c, 120, 24);
    for (int i = 0; i < 5; i++)
        debris(c + v3(0, 1, 0), v3(frand2() * 14, 10 + frand() * 14, frand2() * 14), &m_rock, 0.4f + frand() * 0.6f, shade(g_md.face, 160), 3);
    ring(m.tx, m.tz, 40, 1.0f, rgb(255, 200, 120));
    Ship &s = g_ship;
    V3 focus = s.alive ? s.p : s_wreck;
    float dv = sqrtf(dot(focus - c, focus - c));
    s_shake = fmaxf(s_shake, clampf(1.0f - dv / 160.0f, 0, 1) * 0.9f);
    if (dv < 220) sfx(SFX_IMPACT);
    if (!s.alive) return;
    float d = sqrtf(dot(s.p - c, s.p - c));
    if (d < m.r + 2.5f) { s_meteors_hit++; ship_crash("HIT BY A METEOR"); return; }
    float zone = m.r * 3.2f;
    if (d < zone) {
        float k = 1 - d / zone;
        s.hull -= 55 * k;
        s.hitT = 0;
        V3 push = vnorm(s.p - c + v3(0, 2, 0));
        s.v = s.v + push * (12 * k);
        if (s.landed) { s.landed = false; s.pad = -1; cancel_walkers_to_ship(); }
        s_meteors_hit++;
        if (s.hull <= 0) ship_crash("HULL BREACHED");
        else message("METEOR BLAST", "HULL DAMAGED", 1.2f);
    }
}

static void hazards_update(float dt) {
    if (g_md.meteorGap > 0 && s_levelT > 8 && s_clearT < 0) {
        s_metT -= dt;
        if (s_metT <= 0) {
            spawn_meteor();
            s_metT = g_md.meteorGap * (0.5f + frand());
            if (frand() < 0.15f + 0.05f * g_level) s_metT *= 0.25f; // storms come in bursts
        }
    }
    uint16_t trailA = rgb(255, 230, 150), trailB = rgb(200, 40, 10);
    for (int i = 0; i < MAX_METEOR; i++) {
        Meteor &m = g_met[i];
        if (!m.live) continue;
        m.t -= dt;
        m.p = m.p + m.v * dt;
        m.spin += dt * 5;
        for (int k = 0; k < 3; k++) part(m.p + v3(frand2(), frand2(), frand2()) * 0.6f, m.v * 0.05f + v3(frand2(), frand2(), frand2()) * 2, 0.35f + frand() * 0.3f, trailA, trailB, P_FLAME, 2);
        if (m.t <= 0) meteor_impact(m);
    }
    Ship &s = g_ship;
    uint16_t ice0 = rgb(240, 255, 255), ice1 = rgb(80, 160, 220);
    for (int i = 0; i < g_nvent; i++) {
        Vent &v = g_vent[i];
        v.t += dt;
        V3 base = v3(v.x, v.y + 0.3f, v.z);
        if (v.state == VENT_IDLE) {
            if (v.t > v.period) { v.state = VENT_WARN; v.t = 0; }
        } else if (v.state == VENT_WARN) {
            if (frand() < 0.5f) part(base, v3(frand2() * 2, 3 + frand() * 4, frand2() * 2), 0.6f, ice0, ice1, P_ICE, 1);
            if (v.t > 1.6f) { v.state = VENT_ERUPT; v.t = 0; ring(v.x, v.z, 18, 0.6f, ice0); }
        } else {
            for (int k = 0; k < 7; k++)
                part(base, v3(frand2() * 4, 26 + frand() * 18, frand2() * 4), 1.2f + frand() * 1.4f, ice0, ice1, P_ICE, 1 + (frand() < 0.3f));
            if (s.alive) {
                float d = dist2d(s.p.x, s.p.z, v.x, v.z);
                if (d < 7.5f && s.p.y < v.y + 70) {
                    float k = 1 - d / 7.5f;
                    s.v.y += 30 * k * dt;
                    s.v.x += frand2() * 14 * dt;
                    s.v.z += frand2() * 14 * dt;
                    s.hull -= 10 * k * dt;
                    s.hitT = 0;
                    if (s.landed) { s.landed = false; s.pad = -1; cancel_walkers_to_ship(); }
                    if (s.hull <= 0) ship_crash("FROZEN BY A GEYSER");
                }
            }
            if (v.t > 2.8f) { v.state = VENT_IDLE; v.t = 0; v.period = 6 + frand() * 7; }
        }
    }
}

// ---------------------------------------------------------------- effects update
static void effects_update(float dt) {
    float g = g_md.grav;
    for (int i = 0; i < MAX_PART; i++) {
        Part &q = s_part[i];
        if (q.life <= 0) continue;
        q.life -= dt;
        if (q.kind == P_FLAME) {
            q.v = q.v * (1 - 2.5f * dt);
            q.p = q.p + q.v * dt;
            continue;
        }
        q.v.y -= g * dt;
        q.p = q.p + q.v * dt;
        float gh = terrain_h(q.p.x, q.p.z);
        if (q.p.y < gh) {
            if (q.kind == P_SPARK && q.v.y < -2) { q.p.y = gh; q.v.y *= -0.3f; q.v.x *= 0.5f; q.v.z *= 0.5f; }
            else q.life = 0;
        }
    }
    for (int i = 0; i < MAX_DEBRIS; i++) {
        Debris &d = s_debris[i];
        if (!d.live) continue;
        d.life -= dt;
        if (d.life <= 0) { d.live = false; continue; }
        d.v.y -= g * dt;
        d.p = d.p + d.v * dt;
        for (int k = 0; k < 3; k++) d.a[k] += d.w[k] * dt;
        float gh = terrain_h(d.p.x, d.p.z);
        if (d.p.y < gh + 0.3f) {
            d.p.y = gh + 0.3f;
            d.v.y = fabsf(d.v.y) * 0.35f;
            d.v.x *= 0.6f; d.v.z *= 0.6f;
            for (int k = 0; k < 3; k++) d.w[k] *= 0.6f;
        }
    }
    for (int i = 0; i < MAX_RING; i++) {
        Ring &r = s_ring[i];
        if (!r.live) continue;
        r.life -= dt;
        r.r += r.speed * dt;
        if (r.life <= 0) r.live = false;
    }
    // engine flame and the dust it blasts off the ground
    const Ship &s = g_ship;
    if (s.alive && s.thr > 0.04f) {
        Mat3 R = mat_ypr(s.yaw, s.pitch, s.roll);
        V3 dn = mat_mul(R, v3(0, -1, 0));
        V3 noz = s.p + mat_mul(R, v3(0, -0.98f, 0));
        uint16_t f0 = rgb(255, 255, 200), f1 = rgb(220, 60, 10);
        int n = 1 + (int)(s.thr * 5);
        for (int k = 0; k < n; k++) {
            V3 jit = v3(frand2(), frand2(), frand2()) * 2.5f;
            part(noz + dn * 0.3f, s.v + dn * (16 + 12 * frand()) + jit, 0.15f + frand() * 0.15f, f0, f1, P_FLAME, 2);
        }
        float alt = s.alt;
        if (alt < 16) {
            float k = (1 - alt / 16) * s.thr;
            int nd = (int)(k * 7 + frand());
            float gh = terrain_h(s.p.x, s.p.z);
            uint16_t c0 = mixc(g_md.face, E32_WHITE, 40), c1 = shade(g_md.face, 80);
            for (int j = 0; j < nd; j++) {
                float a = frand() * 2 * PI_F, sp = (9 + frand() * 14) * (0.4f + k);
                V3 at = v3(s.p.x + sinf(a) * 1.5f, gh + 0.2f, s.p.z + cosf(a) * 1.5f);
                part(at, v3(sinf(a) * sp, 1.5f + frand() * 4, cosf(a) * sp), 0.7f + frand() * 0.9f, c0, c1, P_DUST, 1);
            }
        }
    }
    if (s_shake > 0) s_shake = fmaxf(0.0f, s_shake - dt * 1.4f);
    if (s_flash > 0) s_flash = fmaxf(0.0f, s_flash - dt * 2.5f);
}

// ---------------------------------------------------------------- player input
// guided mode: next pad worth flying to (crew waiting), then base, round robin
static int next_guide(int from) {
    for (int k = 1; k <= g_npad; k++) {
        int i = (from < 0 ? 0 : from) + k;
        i %= g_npad;
        const Pad &p = g_pad[i];
        if (p.type == PAD_BASE || (p.crew > 0 && !p.lost)) return i;
    }
    return pad_base();
}

static void guided_input(float dt, Input *in) {
    const Ship &s = g_ship;
    uint32_t b = e32_buttons();
    bool touch = e32_touch(NULL, NULL);
    if (s_guide >= 0) { // drop a pad that has nobody left
        const Pad &p = g_pad[s_guide];
        if (p.type == PAD_CREW && (p.crew <= 0 || p.lost)) s_guide = -1;
    }
    // B: tap = next pad, hold = descent brake
    bool brake = false;
    if (b & E32_BTN_B) {
        s_bHeld += dt;
        brake = s_bHeld > 0.35f;
    } else {
        if (s_bHeld > 0 && s_bHeld <= 0.35f) {
            s_guide = next_guide(s_guide >= 0 ? s_guide : pilot_target());
            const Pad &p = g_pad[s_guide];
            char a[32];
            if (p.type == PAD_BASE) snprintf(a, sizeof a, "TARGET: BASE");
            else snprintf(a, sizeof a, "TARGET: PAD %d", s_guide);
            message(a, NULL, 1.0f);
        }
        s_bHeld = 0;
    }
    g_pilot_force = s_guide >= 0 ? s_guide : pilot_target();
    autopilot(dt, in);        // steering (tilt and heading) toward the chosen pad
    g_pilot_force = -1;
#ifdef RR_GUIDED_TEST
    // test build: the autopilot's throttle stands in for the player's thumb, and the
    // target is switched now and then, exercising the guided steering and target cycling
    // like a player: pick the next pad (tap B) only while parked at base, refuelled
    static float swT;
    swT += dt;
    if (s.landed && s.pad == pad_base() && s.fuel > 97 && s.crew == 0 && swT > 3) {
        swT = 0;
        s_guide = next_guide(s_guide >= 0 ? s_guide : pad_base());
        if (g_pad[s_guide].type == PAD_BASE) s_guide = -1;
    }
    if (s.crew >= CABIN || (s_guide >= 0 && s.landed && s.pad == s_guide && g_pad[s_guide].crew == 0)) s_guide = pad_base();
    (void)touch; (void)brake;
    return;
#endif
    float g = g_md.grav, mass = ship_mass();
    if ((b & E32_BTN_A) || touch) {
        in->thr = 1;
    } else if (brake) {
        float ay = (-2.2f - s.v.y) * 2.5f + g;
        in->thr = clampf(ay / fmaxf(0.3f, cosf(s.pitch) * cosf(s.roll)) / (THRUST / mass), 0, 1);
    } else {
        in->thr = 0;
    }
}

static void player_input(Input *in) {
    const Ship &s = g_ship;
    uint32_t b = e32_buttons(), pr = e32_buttons_pressed();
    if (pr & E32_BTN_X) { g_ship.assist = !g_ship.assist; message(g_ship.assist ? "ASSIST ON" : "ASSIST OFF", NULL, 1.0f); }
    if (pr & E32_BTN_Y) s_cammode ^= 1;
    float fwd = 0, right = 0;
    if (b & E32_BTN_UP) fwd += 1;
    if (b & E32_BTN_DOWN) fwd -= 1;
    if (b & E32_BTN_RIGHT) right += 1;
    if (b & E32_BTN_LEFT) right -= 1;
    int lx = e32_axis(E32_AXIS_LX), ly = e32_axis(E32_AXIS_LY);
    if (lx > 60 || lx < -60) right = lx / 512.0f;
    if (ly > 60 || ly < -60) fwd = -ly / 512.0f;
    in->yaw = ((b & E32_BTN_R) ? 1.6f : 0) - ((b & E32_BTN_L) ? 1.6f : 0);
    float g = g_md.grav, mass = ship_mass();
    if (fwd != 0 || right != 0) {
        in->pitch = clampf(fwd, -1, 1) * MAX_TILT;
        in->roll = -clampf(right, -1, 1) * MAX_TILT;
    } else if (s.assist) { // lean against the drift
        tilt_for_accel(-s.v.x * 1.1f, g, -s.v.z * 1.1f, s.yaw, 0.3f, &in->pitch, &in->roll);
    } else {
        in->pitch = in->roll = 0;
    }
    if (b & E32_BTN_A) {
        in->thr = 1;
    } else if (b & E32_BTN_B) { // hold a gentle sink rate
        float ay = (-2.2f - s.v.y) * 2.5f + g;
        float c = cosf(s.pitch) * cosf(s.roll);
        in->thr = clampf(ay / fmaxf(0.3f, c) / (THRUST / mass), 0, 1);
    } else {
        in->thr = 0;
    }
}

// ---------------------------------------------------------------- simulation
static void sim(float dt) {
    g_time += dt;
    s_levelT += dt;
    Input in;
    memset(&in, 0, sizeof in);
    bool ai = g_demo;
#ifdef RR_AUTOPLAY
    ai = true;
#endif
    if (g_ship.alive && s_state != GS_GAMEOVER) {
        if (!ai) { // touch switches to guided flying, the d-pad back to manual
            uint32_t b = e32_buttons();
            if (e32_touch(NULL, NULL)) s_guided = true;
            if ((b & (E32_BTN_UP | E32_BTN_DOWN | E32_BTN_LEFT | E32_BTN_RIGHT)) && e32_has(E32_CAP_PAD)) s_guided = false;
        }
#ifdef RR_GUIDED_TEST
        if (ai) guided_input(dt, &in);
#else
        if (ai) autopilot(dt, &in);
#endif
        else if (s_guided) guided_input(dt, &in);
        else player_input(&in);
    }
    s_in = in;
    ship_update(dt);
    rescue_update(dt);
    hazards_update(dt);
    effects_update(dt);
    Ship &s = g_ship;
    if (s.alive && s.hitT > 0.3f && s_state == GS_PLAY && s.fuel < 20 && s.fuel > 0 && !s.landed) {
        s_lowfuel_beep -= dt;
        if (s_lowfuel_beep <= 0) { sfx(SFX_WARN); s_lowfuel_beep = 1.0f; }
    }
    if (!s.alive) {
        s.deadT += dt;
        if (s.deadT > 3.5f && s_state != GS_GAMEOVER) {
            if (s_lives > 0) {
                spawn_ship();
                message("NEW LANDER", NULL, 1.5f);
            } else {
                s_state = GS_GAMEOVER;
                s_stateT = 0;
                e32_log("t=%.1f GAME OVER score=%d level=%d", g_time, s_score, g_level + 1);
                if (s_score > s_hi && !g_demo) { s_hi = s_score; e32_file_write("hiscore", &s_hi, sizeof s_hi); }
            }
        }
    }
    if (s_clearT >= 0) {
        s_clearT += dt;
        if (s_clearT > 4.5f) start_level(g_level + 1);
    }
    if (s_msg_t > 0) s_msg_t -= dt;
    if (s_mode_t > 0) s_mode_t -= dt;
}

// ---------------------------------------------------------------- camera

static void intro_camera(float dt) {
    int st = s_stops[s_stop];
    V3 want, look;
    if (st == STOP_OVERVIEW) {
        float cx = 0, cz = 0, R = 0;
        for (int i = 0; i < g_npad; i++) { cx += g_pad[i].x; cz += g_pad[i].z; }
        cx /= g_npad; cz /= g_npad;
        for (int i = 0; i < g_npad; i++) R = fmaxf(R, dist2d(cx, cz, g_pad[i].x, g_pad[i].z));
        float a = g_pad[pad_base()].domeYaw + s_stopT * 0.08f;
        float cy = terrain_h(cx, cz);
        want = v3(cx - sinf(a) * (R + 60), cy + R * 0.8f + 50, cz - cosf(a) * (R + 60));
        look = v3(cx, cy, cz);
    } else {
        const Pad &p = g_pad[st];
        float a = p.domeYaw + PI_F * 0.75f + s_stopT * 0.22f;
        float d = p.type == PAD_BASE ? 40.0f : 30.0f;
        want = v3(p.x - sinf(a) * d, p.y + 16, p.z - cosf(a) * d);
        look = v3((p.x + p.domeX) * 0.5f, p.y + 1.5f, (p.z + p.domeZ) * 0.5f);
    }
    // the overview looks from far away: push the fog out while it shows (the lite renderer
    // sets its own range from the draw-list budget)
    float fe = st == STOP_OVERVIEW ? 480.0f : 260.0f;
#if !GFX_LITE
    g_fog_end += (fe - g_fog_end) * (1 - expf(-3.0f * dt));
    g_fog_start = g_fog_end * 0.35f;
#endif
    float k = 1 - expf(-2.4f * dt);
    if (s_camsnap) { s_campos = want; if (!GFX_LITE) { g_fog_end = fe; g_fog_start = fe * 0.35f; } s_look = look; s_camsnap = false; }
    s_campos = s_campos + (want - s_campos) * k;
    s_look = s_look + (look - s_look) * k;
    float gh = terrain_h(s_campos.x, s_campos.z);
    if (s_campos.y < gh + 4) s_campos.y = gh + 4;
    float dx = s_look.x - s_campos.x, dz = s_look.z - s_campos.z;
    float hd = fmaxf(0.5f, sqrtf(dx * dx + dz * dz));
    gfx_camera(s_campos.x, s_campos.y, s_campos.z, atan2f(dx, dz), atan2f(s_campos.y - s_look.y, hd), 70, 0, 10);
}

static void update_camera(float dt) {
    if (s_introT >= 0 && s_state != GS_TITLE) { intro_camera(dt); return; }
#if !GFX_LITE
    g_fog_start = 90;
    g_fog_end = 260;
#endif
    const Ship &s = g_ship;
    V3 focus = s.alive ? s.p : s_wreck;
    float yawT, dist, height, ahead;
    if (s_state == GS_TITLE) {
        yawT = g_time * 0.12f;
        dist = 30; height = 10; ahead = 0;
    } else if (!s.alive) {
        yawT = s_camyaw + dt * 0.4f;
        dist = 34; height = 16; ahead = 0;
    } else if (s_cammode == 1) {
        yawT = s.yaw;
        dist = 70; height = 62; ahead = 0;
    } else {
        yawT = s.yaw;
        dist = 15 + clampf(s.alt * 0.18f, 0, 18);
        height = 3 + dist * 0.12f;
        ahead = 16;
    }
    float k = 1 - expf(-2.2f * dt);
    if (s_camsnap) s_camyaw = yawT;
    else s_camyaw = wrap_pi(s_camyaw + wrap_pi(yawT - s_camyaw) * (s_state == GS_TITLE ? 1.0f : k));
    float fx = sinf(s_camyaw), fz = cosf(s_camyaw);
    V3 want = v3(focus.x - fx * dist, focus.y + height, focus.z - fz * dist);
    float kp = 1 - expf(-5.0f * dt);
    if (s_camsnap) s_campos = want;
    else s_campos = s_campos + (want - s_campos) * kp;
    s_camsnap = false;
    float gh = terrain_h(s_campos.x, s_campos.z);
    if (s_campos.y < gh + 3) s_campos.y = gh + 3;
    V3 look = v3(focus.x + fx * ahead, focus.y - (ahead > 0 ? 1.0f : 0.0f), focus.z + fz * ahead);
    s_look = look;
    float dx = look.x - s_campos.x, dz = look.z - s_campos.z;
    float hd = fmaxf(0.5f, sqrtf(dx * dx + dz * dz));
    float yaw = atan2f(dx, dz), pitch = atan2f(s_campos.y - look.y, hd);
    V3 cp = s_campos;
    if (s_shake > 0) {
        cp = cp + v3(frand2(), frand2(), frand2()) * (s_shake * 0.8f);
        pitch += frand2() * s_shake * 0.02f;
    }
    gfx_camera(cp.x, cp.y, cp.z, yaw, pitch, 70, 0, 24);
}

#if !GFX_LITE
// ---------------------------------------------------------------- rendering: sky
static void draw_sky(void) {
    int hy = (int)g_cam.horizon;
    uint16_t sky = g_md.sky;
    for (int y = 0; y < g_h; y++) {
        uint16_t c;
        if (y >= hy) c = g_fog_col;
        else {
            int d = hy - y;
            c = d > 110 ? 0 : mixc(mixc(sky, g_fog_col, 90), 0, d * 256 / 110);
        }
        uint16_t *row = g_fb + y * g_w;
        for (int x = 0; x < g_w; x++) row[x] = c;
    }
    V3 eye = v3(g_cam.x, g_cam.y, g_cam.z);
    for (int i = 0; i < NSTAR; i++) {
        float sx, sy;
        if (!gfx_world_to_screen(eye + s_star[i] * 1000, &sx, &sy)) continue;
        int x = (int)sx, y = (int)sy;
        if ((unsigned)x >= (unsigned)g_w || y < 0 || y >= hy || y >= g_h) continue;
        int b = s_star_b[i];
        g_fb[y * g_w + x] = rgb(b, b, b + (255 - b) / 3);
    }
    // the sun (the same direction that lights the ground) with a soft glow
    float sx, sy;
    if (gfx_world_to_screen(eye + g_sun * 1000, &sx, &sy)) {
        int cx = (int)sx, cy = (int)sy;
        for (int r = 22; r > 0; r -= 2) {
            int k = (22 - r) * 7;
            for (int y = -r; y <= r; y++) {
                int yy = cy + y;
                if ((unsigned)yy >= (unsigned)g_h) continue;
                int hw = (int)sqrtf((float)(r * r - y * y));
                for (int x = cx - hw; x <= cx + hw; x++)
                    if ((unsigned)x < (unsigned)g_w) {
                        uint16_t &p = g_fb[yy * g_w + x];
                        p = mixc(p, rgb(255, 245, 215), k);
                    }
            }
        }
        gfx_fill_circle2d(cx, cy, 6, E32_WHITE);
    }
    // the parent planet, lit from the sun's side, with bands (and rings on KRYOS)
    float az = 0.9f + g_level * 1.7f, el = 0.30f;
    V3 pd = v3(sinf(az) * cosf(el), sinf(el), cosf(az) * cosf(el));
    V3 pc = gfx_to_cam(eye + pd * 1000);
    if (pc.z > 0) {
        float px = g_cam.cx + g_cam.f * pc.x / pc.z, py = g_cam.cy - g_cam.f * pc.y / pc.z;
        int r = (int)(g_cam.f * 0.16f);
        V3 sc = gfx_to_cam(eye + g_sun);
        sc = vnorm(sc);
        if (px > -3 * r && px < g_w + 3 * r && py > -2 * r && py < g_h + r) {
            for (int dy = -r; dy <= r; dy++) {
                int yy = (int)py + dy;
                if ((unsigned)yy >= (unsigned)g_h) continue;
                float v = dy / (float)r;
                int hw = (int)(r * sqrtf(fmaxf(0.0f, 1 - v * v)));
                for (int dx = -hw; dx <= hw; dx++) {
                    int xx = (int)px + dx;
                    if ((unsigned)xx >= (unsigned)g_w) continue;
                    float u = dx / (float)r;
                    float w = sqrtf(fmaxf(0.0f, 1 - u * u - v * v));
                    float l = fmaxf(0.0f, u * sc.x - v * sc.y - w * sc.z);
                    float band = 0.5f + 0.5f * sinf((v + 0.12f * u) * 13.0f + sinf(u * 4.0f + v * 9.0f) * 0.9f);
                    uint16_t c = mixc(g_md.planetA, g_md.planetB, (int)(band * 256));
                    g_fb[yy * g_w + xx] = shade(c, (int)((0.07f + 0.93f * l) * 256));
                }
            }
            if (g_md.rings) {
                const float ca = cosf(0.35f), sa = sinf(0.35f);
                for (int k = 0; k < 3; k++) {
                    float rr = r * (1.55f + 0.22f * k);
                    uint16_t rc = shade(g_md.planetB, 200 - k * 50);
                    for (int i = 0; i < 360; i++) {
                        float a = i * PI_F / 180;
                        float ex = cosf(a) * rr, ey = sinf(a) * rr * 0.28f;
                        float rx = ex * ca - ey * sa, ry = ex * sa + ey * ca;
                        bool behind = sinf(a) < 0;
                        if (behind && rx * rx + ry * ry < (float)r * r) continue;
                        int xx = (int)(px + rx), yy = (int)(py + ry);
                        if ((unsigned)xx < (unsigned)g_w && (unsigned)yy < (unsigned)g_h) g_fb[yy * g_w + xx] = rc;
                    }
                }
            }
        }
    }
}

#else
// ---------------------------------------------------------------- rendering: sky
// Lite: called in the LINES pass, after the depth pass, so stars and planets can be hidden
// behind the ground (whose silhouette the depth buffer knows) and the ground below the
// silhouette can be filled in a few wide rectangles.
static void draw_sky(void) {
    e32_clear(s_flash > 0 ? mixc(0, E32_WHITE, (int)(s_flash * 120)) : 0);
    int hy = (int)g_cam.horizon;
    uint16_t sky = mixc(g_md.sky, g_fog_col, 90);
    for (int k = 2; k >= 0; k--) { // horizon glow, darkest band on top
        int y0 = hy - 22 * (k + 1), y1 = hy - 22 * k;
        if (y1 <= 0 || y0 >= g_h) continue;
        if (y0 < 0) y0 = 0;
        gfx_rect(0, y0, g_w, y1 - y0, shade(sky, 90 + (2 - k) * 70), true);
    }
    V3 eye = v3(g_cam.x, g_cam.y, g_cam.z);
    for (int i = 0; i < NSTAR; i++) {
        float sx, sy;
        if (!gfx_world_to_screen(eye + s_star[i] * 1000, &sx, &sy)) continue;
        int x = (int)sx, y = (int)sy;
        if ((unsigned)x >= (unsigned)g_w || y < 0 || y >= hy - 3 || !gfx_lite_sky(x, y)) continue;
        int b = s_star_b[i];
        gfx_pixel(x, y, rgb(b, b, b + (255 - b) / 3));
    }
    float sx, sy;
    if (gfx_world_to_screen(eye + g_sun * 1000, &sx, &sy) && gfx_lite_sky((int)sx, (int)sy)) {
        gfx_circle((int)sx, (int)sy, 10, rgb(120, 100, 60), true);
        gfx_circle((int)sx, (int)sy, 5, E32_WHITE, true);
    }
    float az = 0.9f + g_level * 1.7f, el = 0.30f;
    V3 pd = v3(sinf(az) * cosf(el), sinf(el), cosf(az) * cosf(el));
    V3 pc = gfx_to_cam(eye + pd * 1000);
    if (pc.z > 0) {
        float px = g_cam.cx + g_cam.f * pc.x / pc.z, py = g_cam.cy - g_cam.f * pc.y / pc.z;
        int r = (int)(g_cam.f * 0.16f);
        if (px > -2 * r && px < g_w + 2 * r && py > -r && py < g_h + r) {
            // lit disc, then a dark disc shifted away from the sun: a crescent in two commands
            V3 sc = vnorm(gfx_to_cam(eye + g_sun));
            float lx = sc.x, ly = -sc.y, ll = sqrtf(lx * lx + ly * ly);
            if (ll < 1e-3f) { lx = 1; ly = 0; ll = 1; }
            gfx_circle((int)px, (int)py, r, mixc(g_md.planetA, g_md.planetB, 110), true);
            gfx_circle((int)px, (int)py, r - 4, g_md.planetA, true);
            int ox = (int)(-lx / ll * r * 0.55f), oy = (int)(-ly / ll * r * 0.55f);
            gfx_circle((int)px + ox, (int)py + oy, r, shade(g_md.planetA, 40), true);
            if (g_md.rings) {
                const float ca = cosf(0.35f), sa = sinf(0.35f);
                float rr = r * 1.7f;
                int lx0 = 0, ly0 = 0;
                bool have = false;
                for (int i = 0; i <= 24; i++) {
                    float a = i * 2 * PI_F / 24;
                    float ex = cosf(a) * rr, ey = sinf(a) * rr * 0.28f;
                    int xx = (int)(px + ex * ca - ey * sa), yy = (int)(py + ex * sa + ey * ca);
                    bool behind = sinf(a) < 0 && (xx - px) * (xx - px) + (yy - py) * (yy - py) < (float)r * r;
                    if (have && !behind) gfx_line2d(lx0, ly0, xx, yy, shade(g_md.planetB, 200));
                    lx0 = xx; ly0 = yy; have = !behind;
                }
            }
        }
    }
    // ground below the terrain silhouette (hides sky objects behind the hills)
    for (int x = 0; x < g_w; x += 16) {
        int y = 0;
        for (int k = 0; k < 16; k += GFX_DS) y = y > gfx_lite_ground_top(x + k) ? y : gfx_lite_ground_top(x + k);
        if (y < g_h - 1) gfx_rect(x, y + 2, 16, g_h - y - 2, g_fog_col, true);
    }
}

#endif

// ---------------------------------------------------------------- rendering: objects
static void circle_on_ground(float x, float z, float r, float lift, uint16_t col, int segs, int flags, bool dashed) {
    V3 prev = v3(0, 0, 0);
    for (int i = 0; i <= segs; i++) {
        float a = i * 2 * PI_F / segs;
        float px = x + sinf(a) * r, pz = z + cosf(a) * r;
        V3 p = v3(px, terrain_h(px, pz) + lift, pz);
        if (i > 0 && (!dashed || (i & 1))) gfx_line_w(prev, p, col, flags);
        prev = p;
    }
}

static void draw_astro(V3 b, float face, float phase, bool walk, bool wave, uint16_t col) {
    V3 f = v3(sinf(face), 0, cosf(face)), r = v3(cosf(face), 0, -sinf(face)), up = v3(0, 1, 0);
    float sw = walk ? sinf(phase) * 0.35f : 0.06f;
    V3 hip = b + up * 0.95f, neck = b + up * 1.45f, sh = b + up * 1.38f;
    int fl = L_Z | L_FOG;
    gfx_line_w(hip, b + r * 0.16f + f * sw, col, fl);
    gfx_line_w(hip, b - r * 0.16f - f * sw, col, fl);
    gfx_line_w(hip, neck, col, fl);
    gfx_line_w(neck - f * 0.22f, hip - f * 0.22f, shade(col, 150), fl); // backpack
    gfx_line_w(sh, sh + r * 0.3f - up * 0.5f - f * sw * 0.6f, col, fl);
    if (wave) gfx_line_w(sh, sh - r * (0.3f + 0.25f * sinf(g_time * 9 + phase)) + up * 0.55f, col, fl);
    else gfx_line_w(sh, sh - r * 0.3f - up * 0.5f + f * sw * 0.6f, col, fl);
    V3 h = b + up * 1.7f;
    V3 d0 = h + up * 0.2f, d1 = h + r * 0.2f, d2 = h - up * 0.2f, d3 = h - r * 0.2f;
    gfx_line_w(d0, d1, col, fl); gfx_line_w(d1, d2, col, fl); gfx_line_w(d2, d3, col, fl); gfx_line_w(d3, d0, col, fl);
    gfx_line_w(h + f * 0.18f - r * 0.1f, h + f * 0.18f + r * 0.1f, rgb(255, 200, 60), fl); // visor
}

static void draw_pads(void) {
    const Ship &s = g_ship;
    V3 eye = v3(g_cam.x, g_cam.y, g_cam.z);
    int target = s.alive ? pilot_target() : -1;
    for (int i = 0; i < g_npad; i++) {
        const Pad &p = g_pad[i];
        float d = dist2d(eye.x, eye.z, p.x, p.z);
        bool base = p.type == PAD_BASE;
        uint16_t col = base ? g_md.beam : (p.lost ? C_WARN : (p.crew > 0 ? C_CREW : C_HUD_DIM));
        if (d < g_fog_end + 20) {
            int fl = L_Z | L_FOG;
            float y = p.y + 0.06f;
            circle_on_ground(p.x, p.z, p.r, 0.06f, col, 24, fl, false);
            circle_on_ground(p.x, p.z, p.r - 0.8f, 0.06f, shade(col, 140), 24, fl, true);
            if (base) {
                gfx_line_w(v3(p.x - 2, y, p.z - 2.5f), v3(p.x - 2, y, p.z + 2.5f), col, fl);
                gfx_line_w(v3(p.x + 2, y, p.z - 2.5f), v3(p.x + 2, y, p.z + 2.5f), col, fl);
                gfx_line_w(v3(p.x - 2, y, p.z), v3(p.x + 2, y, p.z), col, fl);
            } else {
                gfx_line_w(v3(p.x - 2.5f, y, p.z), v3(p.x + 2.5f, y, p.z), col, fl);
                gfx_line_w(v3(p.x, y, p.z - 2.5f), v3(p.x, y, p.z + 2.5f), col, fl);
            }
            int lit = (int)(g_time * 10) % 8;
            for (int k = 0; k < 8; k++) {
                float a = k * PI_F / 4;
                V3 lp = v3(p.x + sinf(a) * p.r, p.y + 0.25f, p.z + cosf(a) * p.r);
                gfx_dot(gfx_to_cam(lp), k == lit ? E32_WHITE : shade(col, 160), k == lit ? 3 : 2, L_Z | L_FOG);
            }
            float sc = base ? 6.0f : 3.0f;
            V3 dome = v3(p.domeX, terrain_h(p.domeX, p.domeZ), p.domeZ);
            gfx_mesh(&m_dome, dome, mat_yaw(p.domeYaw), sc, base ? g_md.beam : g_md.edge, C_SILVER, 0);
            V3 door = dome_door(p);
            float face = atan2f(p.x - p.domeX, p.z - p.domeZ);
            {   // airlock frame
                V3 rr = v3(cosf(face), 0, -sinf(face));
                V3 a = door - rr * 0.7f, b = door + rr * 0.7f;
                gfx_line_w(a, a + v3(0, 2.0f, 0), col, L_Z | L_FOG);
                gfx_line_w(b, b + v3(0, 2.0f, 0), col, L_Z | L_FOG);
                gfx_line_w(a + v3(0, 2.0f, 0), b + v3(0, 2.0f, 0), col, L_Z | L_FOG);
            }
            if (base) {
                float bx = p.domeX + cosf(p.domeYaw) * 8, bz = p.domeZ - sinf(p.domeYaw) * 8;
                gfx_mesh(&m_tower, v3(bx, terrain_h(bx, bz), bz), mat_yaw(0), 1, g_md.edge, C_SILVER, 0);
                bool on = ((int)(g_time * 2) & 1) == 0;
                gfx_dot(gfx_to_cam(v3(bx, terrain_h(bx, bz) + 11.3f, bz)), on ? C_WARN : shade(C_WARN, 80), 3, L_Z);
                for (int k = 0; k < 2; k++) {
                    float tx = p.domeX - cosf(p.domeYaw) * (8 + k * 3.2f), tz = p.domeZ + sinf(p.domeYaw) * (8 + k * 3.2f);
                    gfx_mesh(&m_tank, v3(tx, terrain_h(tx, tz), tz), mat_yaw(p.domeYaw), 1.3f, g_md.edge, C_GOLD, 0);
                }
            }
            // crew waiting outside, waving when the lander is near
            if (!base && p.crew > 0 && d < 140) {
                bool near = s.alive && dist2d(s.p.x, s.p.z, p.x, p.z) < 90;
                V3 rr = v3(cosf(face), 0, -sinf(face)), ff = v3(sinf(face), 0, cosf(face));
                int n = p.crew > 4 ? 4 : p.crew;
                for (int c = 0; c < n; c++) {
                    V3 at = door + ff * (1.2f + (c & 1) * 0.8f) + rr * ((c - (n - 1) * 0.5f) * 1.1f);
                    at.y = terrain_h(at.x, at.z);
                    draw_astro(at, face, c * 1.7f, false, near, C_SUIT);
                }
            }
        }
        // beacon beam: crew pads with people, and home when there's a reason to go back
        bool beam = (!base && p.crew > 0) || (base && (s.crew > 0 || s.fuel < 35));
        if (beam) {
            float pulse = 0.65f + 0.35f * sinf(g_time * 4 + i);
            int far = (int)(256 * clampf(1.2f - d / 700.0f, 0.25f, 1.0f) * pulse);
            uint16_t bc = i == target ? E32_WHITE : col;
            for (int k = 0; k < 10; k++) {
                V3 a = v3(p.x, p.y + k * 9.0f, p.z), b = v3(p.x, p.y + (k + 1) * 9.0f, p.z);
                gfx_line_w(a, b, shade(bc, far * (10 - k) / 10), L_Z | (d < 60 ? L_GLOW : 0));
            }
            if (!base && p.o2 < 40 && ((int)(g_time * 4) & 1)) gfx_dot(gfx_to_cam(v3(p.x, p.y + 92, p.z)), C_WARN, 4, L_Z);
        }
    }
    // walking crew
    for (int i = 0; i < MAX_WALK; i++) {
        const Walker &w = s_walk[i];
        if (!w.live) continue;
        float t = clampf(w.t / w.T, 0, 1);
        V3 at = w.a + (w.b - w.a) * t;
        float hop = fabsf(sinf(w.t * PI_F * 2.2f)) * 0.45f; // low gravity bunny hop
        at.y = terrain_h(at.x, at.z) + hop;
        draw_astro(at, atan2f(w.b.x - w.a.x, w.b.z - w.a.z), w.t * 9, true, false, C_SUIT);
    }
    // geysers
    for (int i = 0; i < g_nvent; i++) {
        const Vent &v = g_vent[i];
        if (dist2d(eye.x, eye.z, v.x, v.z) > g_fog_end) continue;
        uint16_t c = v.state == VENT_IDLE ? shade(g_md.edge, 120) : (v.state == VENT_WARN && ((int)(g_time * 8) & 1) ? C_WARN : E32_WHITE);
        circle_on_ground(v.x, v.z, 3.2f, 0.1f, c, 12, L_Z | L_FOG, v.state == VENT_IDLE);
        if (v.state == VENT_ERUPT) {
            float h = fminf(1.0f, v.t * 2) * 55;
            for (int k = 0; k < 5; k++) {
                float ox = frand2() * 1.2f, oz = frand2() * 1.2f;
                gfx_line_w(v3(v.x + ox, v.y, v.z + oz), v3(v.x + ox * 3, v.y + h * (0.6f + 0.4f * frand()), v.z + oz * 3), rgb(200, 240, 255), L_Z | L_FOG);
            }
        }
    }
}

static void draw_ship(void) {
    const Ship &s = g_ship;
    if (!s.alive) return;
    Mat3 R = mat_ypr(s.yaw, s.pitch, s.roll);
    // shadow cast along the sunlight
    float gh = terrain_h(s.p.x, s.p.z);
    if (s.alt < 80) {
        float t = (s.p.y - gh) / g_sun.y;
        float cx = s.p.x - g_sun.x * t, cz = s.p.z - g_sun.z * t;
        V3 pts[8];
        float k = clampf(1 - s.alt / 80, 0, 1);
        for (int i = 0; i < 8; i++) {
            float a = i * PI_F / 4 + s.yaw;
            float rr = 2.0f * (i & 1 ? 0.85f : 1.0f);
            float px = cx + sinf(a) * rr, pz = cz + cosf(a) * rr;
            pts[i] = gfx_to_cam(v3(px, terrain_h(px, pz) + 0.12f, pz));
        }
        gfx_poly_shadow(pts, 8, 256 - (int)(k * 150));
    }
    uint16_t edge = g_render_mode == 0 ? rgb(255, 255, 255) : E32_WHITE;
    gfx_mesh(&m_desc, s.p, R, 1, edge, C_GOLD, 0);
    gfx_mesh(&m_cabin, s.p, R, 1, edge, C_SILVER, 0);
    gfx_mesh(&m_nozzle, s.p, R, 1, shade(edge, 180), rgb(70, 70, 80), 0);
    int fl = L_Z | L_GLOW;
    for (int i = 0; i < 4; i++) {
        float sx = kFeet[i].x > 0 ? 1.0f : -1.0f, sz = kFeet[i].z > 0 ? 1.0f : -1.0f;
        V3 top = s.p + mat_mul(R, v3(sx * 0.95f, 0.25f, sz * 0.95f));
        V3 foot = s.p + mat_mul(R, kFeet[i]);
        V3 knee = s.p + mat_mul(R, v3(sx * 1.05f, -0.5f, sz * 1.05f));
        gfx_line_w(top, foot, edge, fl);
        gfx_line_w(knee, s.p + mat_mul(R, v3(sx * 1.45f, -1.1f, sz * 1.45f)), shade(edge, 180), L_Z);
        V3 fx = mat_mul(R, v3(0.32f, 0, 0)), fz = mat_mul(R, v3(0, 0, 0.32f));
        gfx_line_w(foot - fx, foot + fx, edge, L_Z);
        gfx_line_w(foot - fz, foot + fz, edge, L_Z);
    }
    // antenna and navigation lights
    V3 ant = s.p + mat_mul(R, v3(0.3f, 1.5f, -0.3f));
    gfx_line_w(ant, s.p + mat_mul(R, v3(0.5f, 2.4f, -0.5f)), edge, L_Z);
    bool blink = ((int)(g_time * 3) & 1) == 0;
    gfx_dot(gfx_to_cam(s.p + mat_mul(R, v3(1.2f, 0.45f, 0))), blink ? rgb(80, 255, 80) : rgb(0, 80, 0), 2, L_Z);
    gfx_dot(gfx_to_cam(s.p + mat_mul(R, v3(-1.2f, 0.45f, 0))), blink ? rgb(255, 60, 60) : rgb(80, 0, 0), 2, L_Z);
    if (((int)(g_time * 5) % 5) == 0) gfx_dot(gfx_to_cam(s.p + mat_mul(R, v3(0.5f, 2.4f, -0.5f))), E32_WHITE, 3, L_Z);
    // engine cone
    if (s.thr > 0.04f) {
        V3 dn = mat_mul(R, v3(0, -1, 0));
        float len = 1.2f + s.thr * (4.0f + frand() * 1.6f);
        V3 tip = s.p + mat_mul(R, v3(0, -0.98f, 0)) + dn * len;
        uint16_t c0 = rgb(255, 240, 160), c1 = rgb(255, 120, 30);
        for (int k = 0; k < 6; k++) {
            float a = k * PI_F / 3 + g_time * 7;
            V3 rim = s.p + mat_mul(R, v3(sinf(a) * 0.42f, -0.98f, cosf(a) * 0.42f));
            gfx_line_w(rim, tip, k & 1 ? c1 : c0, L_Z | L_GLOW);
        }
    }
    // landing aid: where we'll touch down, coloured by whether it's survivable
    if (!s.landed && s.alt < 70) {
        float hs = sqrtf(s.v.x * s.v.x + s.v.z * s.v.z);
        bool fast = -s.v.y > SAFE_VY * 0.85f || hs > SAFE_HS * 0.85f;
        bool marg = -s.v.y > SAFE_VY * 0.6f || hs > SAFE_HS * 0.6f;
        uint16_t c = fast ? C_WARN : (marg ? rgb(255, 220, 60) : C_OK);
        V3 bot = s.p + v3(0, -1.0f, 0), gp = v3(s.p.x, gh + 0.1f, s.p.z);
        int n = (int)(s.alt / 1.5f) + 1;
        for (int i = 0; i < n; i += 2) {
            V3 a = bot + (gp - bot) * ((float)i / n), b = bot + (gp - bot) * ((float)(i + 1) / n);
            gfx_line_w(a, b, shade(c, 170), L_Z);
        }
        gfx_line_w(gp + v3(-1, 0, 0), gp + v3(1, 0, 0), c, L_Z);
        gfx_line_w(gp + v3(0, 0, -1), gp + v3(0, 0, 1), c, L_Z);
    }
}

static void draw_effects(void) {
    // meteors and their warning rings
    for (int i = 0; i < MAX_METEOR; i++) {
        const Meteor &m = g_met[i];
        if (!m.live) continue;
        bool fast = m.t < 1.2f;
        bool on = ((int)(g_time * (fast ? 12 : 5)) & 1) == 0;
        uint16_t rc = on ? C_WARN : shade(C_WARN, 110);
        circle_on_ground(m.tx, m.tz, m.r + 2.5f, 0.15f, rc, 20, L_Z | L_FOG, false);
        circle_on_ground(m.tx, m.tz, m.r * 3.2f, 0.15f, shade(C_WARN, 120), 28, L_Z | L_FOG, true);
        float sx = 0.7f;
        gfx_mesh(&m_rock, m.p, mat_ypr(m.spin, m.spin * 0.7f, m.spin * 1.3f), 1.4f, rgb(255, 200, 120), rgb(120, 60, 40), 0);
        V3 back = vnorm(m.v) * -1.0f;
        gfx_line_w(m.p, m.p + back * 16, rgb(255, 170, 60), L_Z | L_GLOW);
        gfx_line_w(m.p + v3(sx, 0, 0), m.p + back * 9 + v3(sx, 0, 0), rgb(255, 230, 160), L_Z);
    }
    for (int i = 0; i < MAX_RING; i++) {
        const Ring &r = s_ring[i];
        if (!r.live) continue;
        float f = r.life / r.max;
        if (f > 0.3f) circle_on_ground(r.x, r.z, r.r, 0.3f, mixc(g_md.edge, r.col, (int)(256 * f)), 28, L_Z | L_FOG, false);
    }
    for (int i = 0; i < MAX_DEBRIS; i++) {
        const Debris &d = s_debris[i];
        if (!d.live) continue;
        gfx_mesh(d.m, d.p, mat_ypr(d.a[0], d.a[1], d.a[2]), d.scale, g_md.edge, d.col, 0);
    }
    for (int i = 0; i < MAX_PART; i++) {
        const Part &q = s_part[i];
        if (q.life <= 0) continue;
        V3 c = gfx_to_cam(q.p);
        if (c.z < NEAR_Z || c.z > g_fog_end) continue;
        float t = 1 - q.life / q.max;
        uint16_t col = mixc(q.c0, q.c1, (int)(t * 256));
        if (q.kind != P_DUST && q.kind != P_ICE) col = shade(col, (int)(256 * (1 - t * 0.6f)));
        int size = q.size + (c.z < 12 ? 1 : 0);
        gfx_dot(c, col, size, L_Z | L_FOG);
    }
}

static void render_world(void) {
    g_tris_drawn = g_lines_drawn = 0;
#if GFX_LITE
    // pass 1: solid things into the coarse depth buffer; pass 2: the visible lines
    gfx_lite_begin();
    g_dl_limit = GFX_DL_WORLD;
    g_gfx_pass = GFX_PASS_DEPTH;
    terrain_draw();
    draw_pads();
    draw_ship();
    draw_effects();
    g_gfx_pass = GFX_PASS_LINES;
    draw_sky();
    terrain_draw();
    draw_ship(); // the lander first: it must never be the thing that runs out of budget
    draw_pads();
    draw_effects();
    g_dl_limit = GFX_DL_BUDGET;
#else
    draw_sky();
    gfx_clear_z();
    terrain_draw();
    draw_pads();
    draw_ship();
    draw_effects();
#endif
}

// ---------------------------------------------------------------- HUD (into the framebuffer, then text with e32 calls)
// HUD drawing that works on both renderers (the lite one counts draw-list bytes)
#if GFX_LITE
static void txt(int x, int y, const char *s, uint16_t c, int scale) { gfx_text(x, y, s, c, scale); }
static void hud_rect(int x, int y, int w, int h, uint16_t c, bool fill) { gfx_rect(x, y, w, h, c, fill); }
static void hud_circle(int x, int y, int r, uint16_t c, bool fill) { gfx_circle(x, y, r, c, fill); }
static void fb_rect(int x, int y, int w, int h, uint16_t c) { gfx_rect(x, y, w, h, c, false); }
static void fb_fill(int x, int y, int w, int h, uint16_t c) { gfx_rect(x, y, w, h, c, true); }
static void fb_dim(int x, int y, int w, int h) { gfx_rect(x, y, w, h, rgb(0, 10, 18), true); }
#else
static void txt(int x, int y, const char *s, uint16_t c, int scale) { e32_draw_text(x, y, s, c, E32_NO_BG, scale); }
static void hud_rect(int x, int y, int w, int h, uint16_t c, bool fill) { if (fill) e32_fill_rect(x, y, w, h, c); else e32_draw_rect(x, y, w, h, c); }
static void hud_circle(int x, int y, int r, uint16_t c, bool fill) { if (fill) e32_fill_circle(x, y, r, c); else e32_draw_circle(x, y, r, c); }
#endif
static void text_c(int y, const char *s, uint16_t c, int scale) { txt((g_w - e32_text_width(s, scale)) / 2, y, s, c, scale); }

#if !GFX_LITE
static void fb_rect(int x, int y, int w, int h, uint16_t c) {
    gfx_line2d(x, y, x + w - 1, y, c);
    gfx_line2d(x, y + h - 1, x + w - 1, y + h - 1, c);
    gfx_line2d(x, y, x, y + h - 1, c);
    gfx_line2d(x + w - 1, y, x + w - 1, y + h - 1, c);
}
static void fb_fill(int x, int y, int w, int h, uint16_t c) {
    for (int yy = y; yy < y + h; yy++) {
        if ((unsigned)yy >= (unsigned)g_h) continue;
        for (int xx = x; xx < x + w; xx++) if ((unsigned)xx < (unsigned)g_w) g_fb[yy * g_w + xx] = c;
    }
}
static void fb_dim(int x, int y, int w, int h) {
    for (int yy = y; yy < y + h; yy++) {
        if ((unsigned)yy >= (unsigned)g_h) continue;
        for (int xx = x; xx < x + w; xx++) if ((unsigned)xx < (unsigned)g_w) g_fb[yy * g_w + xx] = shade(g_fb[yy * g_w + xx], 90);
    }
}
#endif

static int mm_size(void) { return s_big ? MM : 46; }

static void draw_minimap(void) {
    const int S = mm_size();
    int x0 = g_w - S - 6, y0 = g_h - S - 6;
#if GFX_LITE
    fb_fill(x0, y0, S, S, rgb(0, 10, 18));
#else
    for (int y = 0; y < MM; y++) memcpy(g_fb + (y0 + y) * g_w + x0, g_minimap + y * MM, MM * 2);
#endif
    fb_rect(x0 - 1, y0 - 1, S + 2, S + 2, C_HUD_DIM);
    auto mx = [&](float wx) { return x0 + (int)(wx / TSIZE * S); };
    auto my = [&](float wz) { return y0 + S - 1 - (int)(wz / TSIZE * S); };
    bool blink = ((int)(g_time * 4) & 1) == 0;
    for (int i = 0; i < g_npad; i++) {
        const Pad &p = g_pad[i];
        uint16_t c = p.type == PAD_BASE ? g_md.beam : (p.lost ? C_WARN : (p.crew > 0 ? C_CREW : C_HUD_DIM));
        if (p.type == PAD_CREW && p.crew > 0 && p.o2 < 40 && !blink) continue;
        fb_fill(mx(p.x) - 1, my(p.z) - 1, 3, 3, c);
    }
    for (int i = 0; i < g_nvent; i++) if (g_vent[i].state != VENT_IDLE) fb_fill(mx(g_vent[i].x), my(g_vent[i].z), 2, 2, E32_WHITE);
    for (int i = 0; i < MAX_METEOR; i++) {
        if (!g_met[i].live) continue;
        int x = mx(g_met[i].tx), y = my(g_met[i].tz);
        gfx_line2d(x - 2, y - 2, x + 2, y + 2, C_WARN);
        gfx_line2d(x - 2, y + 2, x + 2, y - 2, C_WARN);
    }
    const Ship &s = g_ship;
    if (s.alive) {
        int x = mx(s.p.x), y = my(s.p.z);
        gfx_line2d(x, y, x + (int)(sinf(s.yaw) * 6), y - (int)(cosf(s.yaw) * 6), E32_WHITE);
        fb_fill(x - 1, y - 1, 3, 3, E32_WHITE);
    }
}

static void draw_attitude(int cx, int cy, int r) {
    const Ship &s = g_ship;
    // ball: horizon line shifted by pitch, rotated by roll
    float off = clampf(s.pitch / MAX_TILT, -1.2f, 1.2f) * r * 0.6f;
    float ca = cosf(s.roll), sa = sinf(s.roll);
#if GFX_LITE
    hud_circle(cx, cy, r, rgb(10, 20, 50), true);
    hud_circle(cx, cy, r, C_HUD_DIM, false);
    float px = off * sa, py = -off * ca; // closest point of the horizon line to the centre
    float h = sqrtf(fmaxf(0.0f, r * r - off * off)) * 0.95f;
    gfx_line2d((int)(cx + px - ca * h), (int)(cy + py - sa * h), (int)(cx + px + ca * h), (int)(cy + py + sa * h), shade(g_md.face, 200));
    gfx_line2d(cx - r / 2, cy, cx - 4, cy, C_CREW);
    gfx_line2d(cx + 4, cy, cx + r / 2, cy, C_CREW);
#else
    for (int y = -r; y <= r; y++) {
        int hw = (int)sqrtf((float)(r * r - y * y));
        for (int x = -hw; x <= hw; x++) {
            float v = -x * sa + y * ca; // distance below the tilted horizon
            int xx = cx + x, yy = cy + y;
            if ((unsigned)xx >= (unsigned)g_w || (unsigned)yy >= (unsigned)g_h) continue;
            g_fb[yy * g_w + xx] = v > -off ? shade(g_md.face, 70) : rgb(10, 20, 50);
        }
    }
    gfx_line2d(cx - r / 2, cy, cx - 4, cy, C_CREW);
    gfx_line2d(cx + 4, cy, cx + r / 2, cy, C_CREW);
    fb_fill(cx - 1, cy - 1, 3, 3, C_CREW);
    for (int a = 0; a < 48; a++) {
        float t = a * 2 * PI_F / 48;
        int x = cx + (int)(sinf(t) * r), y = cy + (int)(cosf(t) * r);
        if ((unsigned)x < (unsigned)g_w && (unsigned)y < (unsigned)g_h) g_fb[y * g_w + x] = C_HUD_DIM;
    }
#endif
}

static void draw_hud_fb(void) {
    const Ship &s = g_ship;
    const int top = s_big ? 56 : 44;
    fb_dim(4, 2, 104, 40);
    fb_dim(g_w - 106, 2, 102, s_lost ? 50 : 40);
    fb_dim(g_w - 100, top - 2, 70, 62);
    fb_dim(g_w / 2 - 70, 10, 140, 40);
    // left: fuel and hull gauges
    int gx = 8, gy = top + 2, gh = s_big ? 110 : g_h - gy - 22;
    fb_dim(gx - 3, gy - 3, 31, gh + 16);
    fb_rect(gx, gy, 9, gh, C_HUD_DIM);
    fb_rect(gx + 16, gy, 9, gh, C_HUD_DIM);
    int fh = (int)(gh * s.fuel / 100), hh = (int)(gh * fmaxf(0.0f, s.hull) / 100);
    uint16_t fc = s.fuel > 35 ? C_OK : (s.fuel > 18 ? rgb(255, 220, 60) : C_WARN);
    uint16_t hc = s.hull > 50 ? C_OK : (s.hull > 25 ? rgb(255, 220, 60) : C_WARN);
    fb_fill(gx + 1, gy + gh - 1 - fh, 7, fh, fc);
    fb_fill(gx + 17, gy + gh - 1 - hh, 7, hh, hc);
    // right: vertical speed tape
    int tx = g_w - 22, ty = top + 2, th = s_big ? 110 : g_h - ty - mm_size() - 18;
    fb_dim(tx - 4, ty - 3, 22, th + 18);
    fb_rect(tx, ty, 10, th, C_HUD_DIM);
    float vy = clampf(s.v.y, -12, 12);
    int mid = ty + th / 2;
    int safe = (int)(SAFE_VY / 12 * th / 2);
    fb_fill(tx + 1, mid, 8, safe, rgb(0, 60, 20));
    int vp = mid - (int)(vy / 12 * th / 2);
    uint16_t vc = -s.v.y > SAFE_VY ? C_WARN : C_OK;
    fb_fill(tx - 3, vp - 1, 16, 3, vc);
    gfx_line2d(tx, mid, tx + 9, mid, C_HUD);
    if (s_big) draw_attitude(36, g_h - 36, 26);
    draw_minimap();
    if (s.hitT < 0.3f && s.alive) { fb_rect(0, 0, g_w, g_h, C_WARN); fb_rect(1, 1, g_w - 2, g_h - 2, C_WARN); }
}

static void draw_hud_text(void) {
    const Ship &s = g_ship;
    char buf[64];
    snprintf(buf, sizeof buf, "SCORE %06d", s_score);
    txt(8, 5, buf, C_HUD, 1);
    snprintf(buf, sizeof buf, "MOON %d %s", g_level + 1, g_md.name);
    txt(8, 16, buf, C_HUD_DIM, 1);
    for (int i = 0; i < s_lives && i < 6; i++) { // spare landers
        int x = 10 + i * 14, y = 30;
        hud_rect(x, y, 8, 4, C_HUD_DIM, false);
        gfx_line2d(x + 1, y + 4, x - 1, y + 8, C_HUD_DIM);
        gfx_line2d(x + 6, y + 4, x + 8, y + 8, C_HUD_DIM);
        hud_rect(x + 2, y - 3, 4, 3, C_HUD_DIM, false);
    }
    snprintf(buf, sizeof buf, "HI %06d", s_hi > s_score ? s_hi : s_score);
    txt(g_w - 8 - e32_text_width(buf, 1), 5, buf, C_HUD, 1);
    txt(g_w - 98, 17, "CABIN", C_HUD_DIM, 1);
    for (int i = 0; i < CABIN; i++) {
        int x = g_w - 62 + i * 13, y = 16;
        if (i < s.crew) { hud_circle(x + 4, y + 2, 2, C_SUIT, true); hud_rect(x + 2, y + 5, 5, 5, C_SUIT, true); }
        else hud_rect(x, y, 9, 10, C_HUD_DIM, false);
    }
    snprintf(buf, sizeof buf, "SAVED %d/%d", s_rescued, s_total);
    txt(g_w - 8 - e32_text_width(buf, 1), 30, buf, C_HUD_DIM, 1);
    if (s_lost) {
        snprintf(buf, sizeof buf, "LOST %d", s_lost);
        txt(g_w - 8 - e32_text_width(buf, 1), 40, buf, C_WARN, 1);
    }
    const int top = s_big ? 56 : 44;
    const int gy = top + 2, gh = s_big ? 110 : g_h - gy - 22;
    txt(10, gy + gh + 4, "F", s.fuel < 20 ? C_WARN : C_HUD_DIM, 1);
    txt(26, gy + gh + 4, "H", s.hull < 30 ? C_WARN : C_HUD_DIM, 1);

    // right column: altitude and speeds
    int rx = g_w - 92, ry = top + 2;
    snprintf(buf, sizeof buf, "ALT %4.0f", s.alive ? s.alt : 0.0f);
    txt(rx - 4, ry, buf, C_HUD, 1);
    float hs = sqrtf(s.v.x * s.v.x + s.v.z * s.v.z);
    snprintf(buf, sizeof buf, "V/S %+4.1f", s.v.y);
    txt(rx - 4, ry + 12, buf, -s.v.y > SAFE_VY ? C_WARN : C_HUD, 1);
    snprintf(buf, sizeof buf, "H/S %4.1f", hs);
    txt(rx - 4, ry + 24, buf, hs > SAFE_HS ? C_WARN : C_HUD, 1);
    snprintf(buf, sizeof buf, "THR %3d%%", (int)(s.thr * 100));
    txt(rx - 4, ry + 36, buf, C_HUD_DIM, 1);
    if (s_guided) txt(rx - 4, ry + 48, "GUIDED", C_OK, 1);
    else if (s.assist && s_state != GS_TITLE) txt(rx - 4, ry + 48, "ASSIST", C_OK, 1);

    // navigation: where to go next (the same planner the autopilot uses)
    if (s.alive) {
        int t = s_guided && s_guide >= 0 ? s_guide : pilot_target();
        const Pad &p = g_pad[t];
        float d = dist2d(s.p.x, s.p.z, p.x, p.z);
        float rel = wrap_pi(atan2f(p.x - s.p.x, p.z - s.p.z) - g_cam.yaw);
        int cx = g_w / 2, cy = 24;
        hud_circle(cx, cy, 11, C_HUD_DIM, false);
        int ex = cx + (int)(sinf(rel) * 10), ey = cy - (int)(cosf(rel) * 10);
        gfx_line2d(cx, cy, ex, ey, p.type == PAD_BASE ? g_md.beam : C_CREW);
        hud_circle(ex, ey, 2, p.type == PAD_BASE ? g_md.beam : C_CREW, true);
        if (p.type == PAD_BASE) snprintf(buf, sizeof buf, "BASE %dM", (int)d);
        else snprintf(buf, sizeof buf, "CREW x%d  %dM  O2 %d:%02d", p.crew, (int)d, (int)p.o2 / 60, (int)p.o2 % 60);
        text_c(40, buf, p.type == PAD_CREW && p.o2 < 40 ? C_WARN : C_HUD, 1);
    }

    // status line
    const char *st = NULL;
    uint16_t sc = C_HUD;
    if (s.alive && s.landed && s.pad >= 0) {
        const Pad &p = g_pad[s.pad];
        if (p.type == PAD_BASE) st = s.crew > 0 ? "UNLOADING" : (s.fuel < 99.5f ? "REFUELING" : "READY");
        else if (p.crew > 0 || g_walkers_to_ship > 0) st = s.crew + g_walkers_to_ship >= CABIN && p.crew > 0 ? "CABIN FULL" : "BOARDING";
    } else if (s.alive && s.fuel <= 0) { st = "OUT OF FUEL"; sc = C_WARN; }
    else if (s.alive && s.fuel < 20 && ((int)(g_time * 3) & 1)) { st = "LOW FUEL"; sc = C_WARN; }
    else if (s.alive && !s.landed && s.alt < 25 && s.v.y < -0.5f) {
        bool ok = -s.v.y <= SAFE_VY && hs <= SAFE_HS;
        st = ok ? "DESCENT OK" : "TOO FAST";
        sc = ok ? C_OK : C_WARN;
    }
    if (st) text_c(g_h - 22, st, sc, 1);
    if (s_msg_t > 0) {
        int my = s_big ? g_h / 2 + 56 : g_h / 2 + 22;
        text_c(my, s_msg, C_HUD, 2);
        if (s_msg2[0]) text_c(my + 20, s_msg2, C_HUD_DIM, 1);
    }
    if (s_mode_t > 0) {
        static const char *names[] = {"PHOSPHOR", "VECTOR", "SOLID"};
        snprintf(buf, sizeof buf, "STYLE: %s", names[g_render_mode]);
        text_c(g_h - 36, buf, C_HUD, 1);
    }
}

// briefing: a bracket around the pad being shown, and what to do there
static void draw_brief_marker(void) {
    int st = s_stops[s_stop];
    if (st == STOP_OVERVIEW) { // label every pad on the overview
        for (int i = 0; i < g_npad; i++) {
            float sx, sy;
            const Pad &p = g_pad[i];
            if (!gfx_world_to_screen(v3(p.x, p.y + 3, p.z), &sx, &sy)) continue;
            uint16_t c = p.type == PAD_BASE ? g_md.beam : C_CREW;
            int x = (int)sx, y = (int)sy, r = 7;
            fb_rect(x - r, y - r, 2 * r + 1, 2 * r + 1, c);
            gfx_line2d(x, y - r, x, y - r - 10, c);
        }
        return;
    }
    const Pad &p = g_pad[st];
    float sx, sy;
    if (!gfx_world_to_screen(v3(p.x, p.y + 1, p.z), &sx, &sy)) return;
    int x = (int)sx, y = (int)sy, r = 26 + (int)(4 * sinf(g_time * 6));
    uint16_t c = p.type == PAD_BASE ? g_md.beam : C_CREW;
    for (int k = -1; k <= 1; k += 2)
        for (int j = -1; j <= 1; j += 2) {
            gfx_line2d(x + k * r, y + j * r, x + k * (r - 9), y + j * r, c);
            gfx_line2d(x + k * r, y + j * r, x + k * r, y + j * (r - 9), c);
        }
}

static void draw_brief_text(void) {
    char a[64], b[64];
    snprintf(a, sizeof a, "MISSION BRIEFING - MOON %d %s", g_level + 1, g_md.name);
    text_c(8, a, C_HUD, 1);
    int pads = 0;
    for (int i = 0; i < g_npad; i++) if (g_pad[i].type == PAD_CREW) pads++;
    snprintf(b, sizeof b, "GRAVITY %.1f   %d CREW ON %d PADS%s%s", g_md.grav, s_total, pads,
             g_md.lava ? "   LAVA" : "", g_nvent ? "   GEYSERS" : "");
    text_c(22, b, C_HUD_DIM, 1);
    int st = s_stops[s_stop];
    const char *l1, *l2 = b;
    if (st == STOP_OVERVIEW) {
        l1 = "SURVEY ZONE";
        snprintf(b, sizeof b, "FLY TO EACH PAD, LAND SOFTLY, BRING THE CREW HOME");
    } else if (g_pad[st].type == PAD_BASE) {
        l1 = "HOME BASE";
        snprintf(b, sizeof b, "DROP OFF CREW - REFUEL - REPAIR. YOU START HERE");
    } else {
        const Pad &p = g_pad[st];
        snprintf(a, sizeof a, "PAD %d: %d CREW", st, p.crew);
        l1 = a;
        float d = dist2d(p.x, p.z, g_pad[pad_base()].x, g_pad[pad_base()].z);
        snprintf(b, sizeof b, "OXYGEN %d:%02d   %dM FROM BASE%s", (int)p.o2 / 60, (int)p.o2 % 60, (int)d,
                 p.y - g_pad[pad_base()].y > 10 ? "   ON A MESA" : "");
    }
    text_c(g_h - 52, l1, st >= 0 && g_pad[st].type == PAD_CREW ? C_CREW : C_HUD, 2);
    text_c(g_h - 30, l2, C_HUD, 1);
    if (((int)(g_time * 2) & 1) == 0) text_c(g_h - 16, "A / START: SKIP", C_HUD_DIM, 1);
    // progress dots
    for (int i = 0; i < s_nstops; i++) {
        int x = g_w / 2 - s_nstops * 6 + i * 12;
        hud_rect(x, 34, 6, 4, i == s_stop ? C_HUD : C_HUD_DIM, i == s_stop);
    }
}

static void draw_title(void) {
    int big = s_big ? 6 : 4;
    int y = s_big ? 30 : 12;
    const char *t = "REGOLITH";
    int w = e32_text_width(t, big);
    txt((g_w - w) / 2 + 3, y + 3, t, shade(g_md.edge, 70), big);
    txt((g_w - w) / 2, y, t, g_md.edge, big);
    text_c(y + big * 9, "R  E  S  C  U  E", E32_WHITE, s_big ? 3 : 2);
    char buf[48];
    snprintf(buf, sizeof buf, "HI SCORE %d", s_hi);
    text_c(y + big * 9 + (s_big ? 30 : 20), buf, C_HUD_DIM, 1);
    if (((int)(g_time * 2.5f) & 1) == 0) text_c(g_h - (s_big ? 74 : 62), s_guided ? "PRESS A" : "PRESS START", E32_WHITE, 2);
    if (s_guided) {
        text_c(g_h - 48 + (s_big ? 0 : 6), "ENGINE: A (OR TOUCH)   NEXT PAD: TAP B", C_HUD_DIM, 1);
        text_c(g_h - 36 + (s_big ? 0 : 4), "BRAKE: HOLD B   THE COMPUTER STEERS", C_HUD_DIM, 1);
    } else {
        text_c(g_h - 48, "TILT: D-PAD  ENGINE: A  BRAKE: B  TURN: L/R", C_HUD_DIM, 1);
        text_c(g_h - 36, "ASSIST: X  CAMERA: Y  STYLE: SELECT", C_HUD_DIM, 1);
    }
    text_c(g_h - 22 + (s_big ? 0 : 6), "LAND SOFTLY. SAVE THE CREWS. WATCH THE SKY.", C_HUD, 1);
}

// ---------------------------------------------------------------- app
void app_init(void) {
#ifdef RR_SEED
    e32_random_seed(RR_SEED);
#endif
    gfx_init();
    g_fog_start = 90;
    g_fog_end = 260;
    s_big = g_h >= 280;
    s_guided = !e32_has(E32_CAP_PAD); // two-button boards: the computer steers
    s_guide = -1;
    C_HUD = E32_RGB(120, 230, 255); C_HUD_DIM = E32_RGB(50, 110, 140); C_WARN = E32_RGB(255, 70, 50);
    C_OK = E32_RGB(90, 255, 120); C_GOLD = E32_RGB(210, 165, 60); C_SILVER = E32_RGB(175, 180, 190);
    C_CREW = E32_RGB(255, 215, 60); C_SUIT = E32_RGB(245, 245, 245);
    for (int i = 0; i < NSTAR; i++) {
        float a = frand() * 2 * PI_F, e = asinf(frand() * 0.98f);
        s_star[i] = v3(sinf(a) * cosf(e), sinf(e), cosf(a) * cosf(e));
        s_star_b[i] = (uint8_t)(70 + frand() * 185);
    }
#if GFX_LITE
    // the big buffers live on the heap: the ESP32 has far more heap than static RAM
    s_part = (Part *)calloc(MAX_PART, sizeof(Part));
    s_snd_thrust = (uint8_t *)malloc(SND_THRUST);
    s_snd_boom = (uint8_t *)malloc(SND_BOOM);
    s_snd_impact = (uint8_t *)malloc(SND_IMPACT);
    if (!s_part || !s_snd_thrust || !s_snd_boom || !s_snd_impact) e32_log("regolith: out of memory");
    e32_log("regolith: lite renderer, %u bytes of heap left", (unsigned)e32_free_heap());
#endif
    build_meshes();
    gen_sounds();
    if (e32_file_read("hiscore", &s_hi, sizeof s_hi) != (int32_t)sizeof s_hi) s_hi = 10000;
#ifdef RR_MODE
    g_render_mode = RR_MODE;
#endif
#ifdef RR_AUTOPLAY
    new_game(false);
    s_state = GS_PLAY;
    e32_log("REGOLITH RESCUE autoplay test, screen %dx%d, %s renderer", g_w, g_h, GFX_LITE ? "lite (vector)" : "full");
#else
    new_game(true);
    s_state = GS_TITLE;
#endif
    s_camsnap = true;
}

void app_frame(uint32_t dt_ms) {
    uint32_t t0 = e32_micros();
    float dt = clampf(dt_ms / 1000.0f, 0.0f, 0.05f);
#ifdef RR_AUTOPLAY
    dt = 1.0f / 60.0f;
#endif
    uint32_t pressed = e32_buttons_pressed();
    if (pressed & E32_BTN_SELECT) { g_render_mode = (g_render_mode + 1) % 3; s_mode_t = 1.5f; }
    s_stateT += dt;
    switch (s_state) {
    case GS_TITLE: {
        bool touch = e32_touch(NULL, NULL);
        if (s_stateT > 0.5f && ((pressed & (E32_BTN_START | E32_BTN_A)) || touch)) {
            new_game(false);
            s_state = GS_PLAY;
            s_stateT = 0;
            s_camsnap = true;
            break;
        }
        sim(dt);
        if (s_stateT > 75) { new_game(true); s_stateT = 0; s_camsnap = true; }
        break;
    }
    case GS_PLAY:
        if (s_introT >= 0) { // the world waits while the briefing plays
            g_time += dt;
            effects_update(dt);
            intro_update(dt, pressed);
            break;
        }
        if (pressed & (E32_BTN_START | E32_BTN_MENU)) { s_state = GS_PAUSE; break; }
        sim(dt);
        break;
    case GS_PAUSE:
        if (pressed & (E32_BTN_START | E32_BTN_A)) s_state = GS_PLAY;
        break;
    case GS_GAMEOVER:
        sim(dt);
#ifdef RR_AUTOPLAY
        if (s_stateT > 3) { new_game(false); s_state = GS_PLAY; s_stateT = 0; s_camsnap = true; }
#else
        if (s_stateT > 6 || (s_stateT > 1.5f && (pressed & (E32_BTN_START | E32_BTN_A)))) {
            new_game(true);
            s_state = GS_TITLE;
            s_stateT = 0;
            s_camsnap = true;
        }
#endif
        break;
    }

    update_camera(dt);
    render_world();
    bool brief = s_introT >= 0 && s_state == GS_PLAY;
    if (brief) { fb_dim(0, 0, g_w, 44); fb_dim(0, g_h - 58, g_w, 58); draw_brief_marker(); }
    else if (s_state != GS_TITLE) draw_hud_fb();
    else fb_dim(16, g_h - 54, g_w - 32, 46);
#if !GFX_LITE
    if (s_flash > 0) {
        int k = (int)(s_flash * 140);
        for (int i = 0; i < g_w * g_h; i++) g_fb[i] = mixc(g_fb[i], E32_WHITE, k);
    }
#endif
    gfx_present();
    if (s_state == GS_TITLE) {
        draw_title();
    } else {
        if (brief) draw_brief_text();
        else draw_hud_text();
        if (s_state == GS_PAUSE) text_c(g_h / 2 - 12, "PAUSED", E32_WHITE, 3);
        if (s_state == GS_GAMEOVER) {
            text_c(g_h / 2 - 30, "GAME OVER", C_WARN, 4);
            char buf[40];
            snprintf(buf, sizeof buf, "SCORE %d", s_score);
            text_c(g_h / 2 + 10, buf, C_HUD, 2);
        }
    }
    // engine rumble on the sample channel when nothing louder is playing
    if (g_ship.alive && g_ship.thr > 0.15f && s_state == GS_PLAY && !e32_audio_busy())
        e32_play_samples(s_snd_thrust, SND_THRUST, 11025); // ~0.15-0.3 s loop

    s_prof_us += e32_micros() - t0;
    if (++s_prof_n == 600) {
        e32_log("t=%.1f frame cpu %.2f ms avg (tris %d, lines %d) moon=%d fuel=%.0f hull=%.0f crew=%d saved=%d/%d lost=%d "
                "score=%d lives=%d landings=%d crashes=%d meteor_hits=%d",
                g_time, s_prof_us / 600.0f / 1000.0f, g_tris_drawn, g_lines_drawn, g_level + 1, g_ship.fuel, g_ship.hull,
                g_ship.crew, s_rescued, s_total, s_lost, s_score, s_lives, s_landings, s_crashes, s_meteors_hit);
        s_prof_us = 0;
        s_prof_n = 0;
    }
}
