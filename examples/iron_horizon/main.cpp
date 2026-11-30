// IRON HORIZON - a vector-style 3D tank battle for e32 (built for the Arduino UNO Q).
//
// Drive a tank across a plain of pyramids, blocks and obelisks under a ring of volcanic
// mountains, and destroy waves of enemy tanks and guided missiles that fight as a squad
// (see ai.cpp). Rendering is a z-buffered software rasterizer (gfx.cpp): shaded faces with
// hidden-line vector edges, a distance-faded ground grid, tumbling debris and shock rings.
//
// Controls: d-pad / left stick = drive (up/down) and turn (left/right); A or B = fire;
//           SELECT = render style (PHOSPHOR / VECTOR / SOLID); START = start / pause.
// Keyboard: arrows, Z/X fire, Shift = style, Enter = start.
// Build flag -DIH_AUTOPLAY: start straight into a game driven by the autopilot (tests).
#include <stdio.h>
#include <string.h>
#include "e32.h"
#include "game.h"

// ---------------------------------------------------------------- state
Obst g_obst[MAX_OBST];
int g_nobst;
Enemy g_en[MAX_EN];
Shell g_shell[MAX_SHELL];
Player g_pl;
int g_wave;
float g_time;
Skill g_skill;
bool g_demo;

enum { GS_TITLE, GS_PLAY, GS_PAUSE, GS_GAMEOVER };
static int s_state;
static float s_stateT;
static int s_hi;
static int s_wave_left, s_max_sim;
static float s_spawn_t, s_clear_t;
static float s_msg_t;
static char s_msg[40];
static float s_mode_t;
static float s_sweep, s_sweep_prev;
static float s_flash;
static uint32_t s_prof_us, s_prof_n;
static int s_kills[EK_COUNT];
static int s_pshots, s_eshots, s_ehits; // accuracy stats for the log

static Mesh m_pyr, m_block, m_obelisk, m_hull, m_trackL, m_trackR, m_turret, m_barrel;
static Mesh m_sting, m_sting_tur, m_seeker, m_shard[3], m_shell;

// colours
static uint16_t C_EDGE, C_OB_EDGE, C_OB_FACE, C_STING, C_SEEK, C_SHELL_P, C_SHELL_E;
static uint16_t C_GRID, C_MTN, C_MTN_EDGE, C_HUD, C_HUD_DIM, C_WARN;

// ---------------------------------------------------------------- effects
#define MAX_SPARK 360
struct Spark { float x, y, z, vx, vy, vz, life, max; uint16_t col; };
static Spark s_spark[MAX_SPARK];
#define MAX_DEBRIS 48
struct Debris { bool live; V3 p, v; float a[3], w[3]; float life; const Mesh *m; float scale; uint16_t col; };
static Debris s_debris[MAX_DEBRIS];
#define MAX_RING 10
struct Ring { bool live; float x, z, r, life; uint16_t col; };
static Ring s_ring[MAX_RING];
#define MAX_CRACK 80
struct Crack { int16_t x0, y0, x1, y1; };
static Crack s_crack[MAX_CRACK];
static int s_ncrack;

// panorama: triangular mountains on the horizon, one of them a volcano
#define NPEAK 26
struct Peak { float a, w, h; };
static Peak s_peak[NPEAK];
#define NSTAR 90
static float s_star[NSTAR][2];
#define NLAVA 40
struct Lava { float a, e, va, ve, life; };
static Lava s_lava[NLAVA];

// ---------------------------------------------------------------- sound
static uint8_t s_snd_shot[3600], s_snd_boom[14000], s_snd_hit[6000];
static uint32_t s_lcg = 12345;
static int noise8(void) { s_lcg = s_lcg * 1103515245u + 12345u; return (int)((s_lcg >> 16) & 255) - 128; }

static void gen_sounds(void) {
    float ph = 0;
    for (int i = 0; i < (int)sizeof s_snd_shot; i++) {
        float t = i / 22050.0f;
        float f = 120 + 1100 * expf(-t * 22);
        ph += f / 22050.0f;
        float env = expf(-t * 14);
        float sq = (ph - floorf(ph)) < 0.5f ? 1.0f : -1.0f;
        int v = (int)(128 + env * (sq * 70 + noise8() * 0.25f));
        s_snd_shot[i] = (uint8_t)clampf((float)v, 0, 255);
    }
    float lp = 0, lp2 = 0;
    for (int i = 0; i < (int)sizeof s_snd_boom; i++) {
        float t = i / 22050.0f;
        lp += (noise8() - lp) * 0.12f;
        lp2 += (lp - lp2) * 0.3f;
        float env = (t < 0.01f ? t / 0.01f : 1.0f) * expf(-t * 4.5f);
        s_snd_boom[i] = (uint8_t)clampf(128 + lp2 * 3.2f * env, 0, 255);
    }
    lp = 0;
    for (int i = 0; i < (int)sizeof s_snd_hit; i++) {
        float t = i / 22050.0f;
        lp += (noise8() - lp) * 0.5f;
        float buzz = ((i / 40) & 1) ? 50.0f : -50.0f;
        float env = expf(-t * 9);
        s_snd_hit[i] = (uint8_t)clampf(128 + (lp * 0.8f + buzz) * env, 0, 255);
    }
}

enum { SFX_SHOT, SFX_ESHOT, SFX_BOOM, SFX_HIT, SFX_PING, SFX_BUMP, SFX_WAVE };
static void sfx(int id) {
    if (g_demo && s_state == GS_TITLE && id != SFX_PING) {
        if (id != SFX_BOOM) return; // keep the attract mode quiet but alive
    }
    switch (id) {
    case SFX_SHOT: e32_play_samples(s_snd_shot, sizeof s_snd_shot, 22050); break;
    case SFX_ESHOT: if (!e32_audio_busy()) e32_tone(180, 70); break;
    case SFX_BOOM: e32_play_samples(s_snd_boom, sizeof s_snd_boom, 22050); break;
    case SFX_HIT: e32_play_samples(s_snd_hit, sizeof s_snd_hit, 22050); break;
    case SFX_PING: if (!e32_audio_busy()) e32_tone(1400, 18); break;
    case SFX_BUMP: if (!e32_audio_busy()) e32_tone(70, 120); break;
    case SFX_WAVE: e32_tone(660, 220); break;
    }
}

// ---------------------------------------------------------------- meshes
static void build_meshes(void) {
    Mesh *m;
    // pyramid, unit base half-size, height 1.6
    m = &m_pyr; mesh_begin(m);
    {
        int a = mesh_v(m, -1, 0, -1), b = mesh_v(m, 1, 0, -1), c = mesh_v(m, 1, 0, 1), d = mesh_v(m, -1, 0, 1), t = mesh_v(m, 0, 1.6f, 0);
        mesh_f4(m, a, b, c, d); mesh_f3(m, a, b, t); mesh_f3(m, b, c, t); mesh_f3(m, c, d, t); mesh_f3(m, d, a, t);
    }
    mesh_end(m);
    m = &m_block; mesh_begin(m); mesh_frustum(m, -1, 1, -1, 1, 0, -1, 1, -1, 1, 2); mesh_end(m);
    // obelisk: tapering shaft with a pointed cap, base half-size 1, height 10
    m = &m_obelisk; mesh_begin(m);
    {
        int b0 = mesh_v(m, -1, 0, -1), b1 = mesh_v(m, 1, 0, -1), b2 = mesh_v(m, 1, 0, 1), b3 = mesh_v(m, -1, 0, 1);
        int t0 = mesh_v(m, -0.7f, 8.6f, -0.7f), t1 = mesh_v(m, 0.7f, 8.6f, -0.7f), t2 = mesh_v(m, 0.7f, 8.6f, 0.7f), t3 = mesh_v(m, -0.7f, 8.6f, 0.7f);
        int ap = mesh_v(m, 0, 10, 0);
        mesh_f4(m, b0, b1, b2, b3);
        mesh_f4(m, b0, b1, t1, t0); mesh_f4(m, b1, b2, t2, t1); mesh_f4(m, b2, b3, t3, t2); mesh_f4(m, b3, b0, t0, t3);
        mesh_f3(m, t0, t1, ap); mesh_f3(m, t1, t2, ap); mesh_f3(m, t2, t3, ap); mesh_f3(m, t3, t0, ap);
    }
    mesh_end(m);
    // HAMMER: hull, two track wedges, turret, barrel (turret space)
    m = &m_hull; mesh_begin(m); mesh_frustum(m, -1.55f, 1.55f, -2.9f, 2.7f, 0.45f, -1.25f, 1.25f, -2.5f, 1.9f, 1.35f); mesh_end(m);
    m = &m_trackL; mesh_begin(m); mesh_frustum(m, -2.2f, -1.5f, -2.9f, 2.9f, 0.0f, -2.2f, -1.5f, -3.3f, 3.4f, 0.95f); mesh_end(m);
    m = &m_trackR; mesh_begin(m); mesh_frustum(m, 1.5f, 2.2f, -2.9f, 2.9f, 0.0f, 1.5f, 2.2f, -3.3f, 3.4f, 0.95f); mesh_end(m);
    m = &m_turret; mesh_begin(m); mesh_frustum(m, -1.15f, 1.15f, -1.5f, 1.2f, 1.35f, -0.8f, 0.8f, -1.2f, 0.45f, 2.25f); mesh_end(m);
    m = &m_barrel; mesh_begin(m); mesh_frustum(m, -0.17f, 0.17f, 0.6f, 4.1f, 1.58f, -0.13f, 0.13f, 0.6f, 4.1f, 1.88f); mesh_end(m);
    // STINGER: low wedge with a small sensor turret
    m = &m_sting; mesh_begin(m); mesh_frustum(m, -1.9f, 1.9f, -2.8f, 3.6f, 0.2f, -1.0f, 1.0f, -2.4f, 0.6f, 1.35f); mesh_end(m);
    m = &m_sting_tur; mesh_begin(m);
    {
        int a = mesh_v(m, -0.6f, 1.35f, -1.4f), b = mesh_v(m, 0.6f, 1.35f, -1.4f), c = mesh_v(m, 0.6f, 1.35f, 0.4f), d = mesh_v(m, -0.6f, 1.35f, 0.4f);
        int t = mesh_v(m, 0, 2.0f, -0.9f), n = mesh_v(m, 0, 1.6f, 2.6f);
        mesh_f4(m, a, b, c, d); mesh_f3(m, a, b, t); mesh_f3(m, b, c, t); mesh_f3(m, d, a, t);
        mesh_f3(m, c, d, n); mesh_f3(m, c, t, n); mesh_f3(m, d, t, n);
    }
    mesh_end(m);
    // SEEKER: a long bipyramid dart
    m = &m_seeker; mesh_begin(m);
    {
        int n = mesh_v(m, 0, 0, 3.0f), a = mesh_v(m, 0, 0.9f, -1.2f), b = mesh_v(m, 0.9f, 0, -1.2f), c = mesh_v(m, 0, -0.9f, -1.2f), d = mesh_v(m, -0.9f, 0, -1.2f), t = mesh_v(m, 0, 0, -2.2f);
        mesh_f3(m, n, a, b); mesh_f3(m, n, b, c); mesh_f3(m, n, c, d); mesh_f3(m, n, d, a);
        mesh_f3(m, t, a, b); mesh_f3(m, t, b, c); mesh_f3(m, t, c, d); mesh_f3(m, t, d, a);
    }
    mesh_end(m);
    for (int i = 0; i < 3; i++) {
        m = &m_shard[i]; mesh_begin(m);
        float s = 0.5f + i * 0.3f;
        int a = mesh_v(m, -s, 0, -s * 0.6f), b = mesh_v(m, s, 0, -s * 0.4f), c = mesh_v(m, 0, 0, s), t = mesh_v(m, 0.1f, s * 0.9f, 0);
        mesh_f3(m, a, b, c); mesh_f3(m, a, b, t); mesh_f3(m, b, c, t); mesh_f3(m, c, a, t);
        mesh_end(m);
    }
    m = &m_shell; mesh_begin(m);
    {
        int n = mesh_v(m, 0, 0, 0.8f), a = mesh_v(m, 0, 0.22f, 0), b = mesh_v(m, 0.22f, 0, 0), c = mesh_v(m, 0, -0.22f, 0), d = mesh_v(m, -0.22f, 0, 0), t = mesh_v(m, 0, 0, -0.8f);
        mesh_f3(m, n, a, b); mesh_f3(m, n, b, c); mesh_f3(m, n, c, d); mesh_f3(m, n, d, a);
        mesh_f3(m, t, a, b); mesh_f3(m, t, b, c); mesh_f3(m, t, c, d); mesh_f3(m, t, d, a);
    }
    mesh_end(m);
}

// ---------------------------------------------------------------- world
static void add_obst(int kind, float x, float z, float s, float h) {
    if (g_nobst >= MAX_OBST) return;
    Obst &o = g_obst[g_nobst++];
    o.kind = kind; o.x = x; o.z = z; o.s = s; o.h = h; o.yaw = frand() * PI_F;
    switch (kind) {
    case OB_PYRAMID: o.r = s * 1.2f; break;
    case OB_BLOCK: o.r = s * 1.25f; break;
    default: o.r = s * 1.3f; break;
    }
}

static void gen_world(void) {
    g_nobst = 0;
    // ring of boundary pylons
    for (int i = 0; i < 40; i++) {
        float a = i * (2 * PI_F / 40);
        add_obst(OB_PYLON, sinf(a) * (ARENA_R + 9), cosf(a) * (ARENA_R + 9), 1.2f, 12.0f);
    }
    int want = 36, tries = 0;
    while (g_nobst < 40 + want && tries++ < 3000) {
        float a = frand() * 2 * PI_F, r = 32 + sqrtf(frand()) * (ARENA_R - 55);
        float x = sinf(a) * r, z = cosf(a) * r;
        float roll = frand(), s, h;
        int kind;
        if (roll < 0.45f) { kind = OB_PYRAMID; s = 4.0f + frand() * 5.5f; h = s * 1.6f; }
        else if (roll < 0.8f) { kind = OB_BLOCK; s = 2.6f + frand() * 3.4f; h = s * (1.2f + frand() * 1.4f); }
        else { kind = OB_OBELISK; s = 1.0f + frand() * 0.5f; h = s * 10.0f; }
        bool ok = true;
        for (int i = 40; i < g_nobst && ok; i++)
            if (dist2d(x, z, g_obst[i].x, g_obst[i].z) < g_obst[i].r + s * 1.3f + 16) ok = false;
        if (ok) add_obst(kind, x, z, s, h);
    }
    // a few clusters make good cover: a small block or obelisk next to some pyramids
    int base = g_nobst;
    for (int i = 40; i < base && g_nobst < MAX_OBST; i += 4) {
        const Obst o = g_obst[i];
        if (o.kind != OB_PYRAMID) continue;
        float a = frand() * 2 * PI_F, d = o.r + 7;
        float x = o.x + sinf(a) * d, z = o.z + cosf(a) * d;
        if (!point_blocked(x, z, 6) && x * x + z * z > 30 * 30) add_obst(OB_BLOCK, x, z, 2.2f, 3.0f);
    }
    // panorama
    for (int i = 0; i < NPEAK; i++) {
        s_peak[i].a = frand() * 2 * PI_F;
        s_peak[i].w = 0.10f + frand() * 0.22f;
        s_peak[i].h = 0.035f + frand() * 0.10f;
    }
    s_peak[0].a = 0.6f; s_peak[0].w = 0.34f; s_peak[0].h = 0.16f; // the volcano
    for (int i = 0; i < NSTAR; i++) {
        s_star[i][0] = frand() * 2 * PI_F;
        s_star[i][1] = 0.08f + frand() * 0.5f;
    }
    memset(s_lava, 0, sizeof s_lava);
}

// ---------------------------------------------------------------- effects
static void spark(V3 p, V3 v, float life, uint16_t col) {
    static int next;
    for (int k = 0; k < MAX_SPARK; k++) {
        Spark &s = s_spark[(next + k) % MAX_SPARK];
        if (s.life > 0) continue;
        s.x = p.x; s.y = p.y; s.z = p.z; s.vx = v.x; s.vy = v.y; s.vz = v.z;
        s.life = s.max = life; s.col = col;
        next = (next + k + 1) % MAX_SPARK;
        return;
    }
}

static void debris(V3 p, V3 v, const Mesh *m, float scale, uint16_t col, float life) {
    for (int i = 0; i < MAX_DEBRIS; i++) {
        Debris &d = s_debris[i];
        if (d.live) continue;
        d.live = true; d.p = p; d.v = v; d.m = m; d.scale = scale; d.col = col; d.life = life;
        for (int k = 0; k < 3; k++) { d.a[k] = frand() * 6.28f; d.w[k] = frand2() * 7; }
        return;
    }
}

static void ring(float x, float z, uint16_t col) {
    for (int i = 0; i < MAX_RING; i++) {
        if (s_ring[i].live) continue;
        s_ring[i].live = true; s_ring[i].x = x; s_ring[i].z = z; s_ring[i].r = 1; s_ring[i].life = 1.0f; s_ring[i].col = col;
        return;
    }
}

static void explode(float x, float y, float z, float size, uint16_t col) {
    uint16_t hot = rgb(255, 230, 120), mid = rgb(255, 140, 30);
    for (int i = 0; i < (int)(70 * size); i++) {
        V3 v = vnorm(v3(frand2(), frand() * 1.2f, frand2())) * (6 + frand() * 22 * size);
        spark(v3(x, y, z), v, 0.5f + frand() * 1.1f, i % 3 == 0 ? col : (i % 3 == 1 ? hot : mid));
    }
    for (int i = 0; i < (int)(6 * size); i++)
        debris(v3(x + frand2(), y, z + frand2()), v3(frand2() * 12, 7 + frand() * 12, frand2() * 12), &m_shard[i % 3], 0.8f + frand(), col, 2.5f + frand() * 2);
    ring(x, z, mid);
    float d = dist2d(x, z, g_pl.x, g_pl.z);
    if (d < 80) g_pl.shake = fmaxf(g_pl.shake, 0.5f * (1 - d / 80));
    if (d < 120) s_flash = fmaxf(s_flash, 0.6f * (1 - d / 120));
    sfx(SFX_BOOM);
}

static void message(const char *m, float t) {
    snprintf(s_msg, sizeof s_msg, "%s", m);
    s_msg_t = t;
}

static void add_score(int pts) {
    if (g_demo) return;
    g_pl.score += pts;
    if (g_pl.score >= g_pl.nextLife) {
        g_pl.nextLife += 25000;
        if (g_pl.lives < 6) { g_pl.lives++; message("BONUS TANK", 2.0f); }
    }
}

static void kill_enemy(int i, bool byPlayer) {
    Enemy &e = g_en[i];
    if (!e.alive) return;
    e.alive = false;
    uint16_t col = e.kind == EK_SEEKER ? C_SEEK : (e.kind == EK_STINGER ? C_STING : C_EDGE);
    explode(e.x, 1.2f, e.z, e.kind == EK_SEEKER ? 0.8f : 1.3f, col);
    if (e.kind == EK_HAMMER) {
        debris(v3(e.x, 1.3f, e.z), v3(frand2() * 5, 16 + frand() * 6, frand2() * 5), &m_turret, 1.0f, col, 5.0f);
        debris(v3(e.x, 1.4f, e.z), v3(frand2() * 9, 12, frand2() * 9), &m_barrel, 1.0f, col, 5.0f);
        debris(v3(e.x - 1.8f, 0.4f, e.z), v3(-6 + frand2() * 3, 6, frand2() * 4), &m_trackL, 1.0f, col, 4.0f);
        debris(v3(e.x + 1.8f, 0.4f, e.z), v3(6 + frand2() * 3, 6, frand2() * 4), &m_trackR, 1.0f, col, 4.0f);
    } else if (e.kind == EK_STINGER) {
        debris(v3(e.x, 1.4f, e.z), v3(frand2() * 5, 15, frand2() * 5), &m_sting_tur, 1.0f, col, 5.0f);
        debris(v3(e.x, 0.6f, e.z), v3(frand2() * 4, 8, frand2() * 4), &m_sting, 0.8f, col, 3.5f);
    }
    if (byPlayer) {
        add_score(g_kind[e.kind].score);
        s_kills[e.kind]++;
        e32_log("t=%.1f wave=%d kill kind=%d state=%d dist=%.0f score=%d", g_time, g_wave, e.kind, e.state,
                dist2d(e.x, e.z, g_pl.x, g_pl.z), g_pl.score);
    }
}

static void player_die(void);

static void player_hit(float dmg, float fromX, float fromZ) {
    if (!g_pl.alive || g_demo) return;
    g_pl.armor -= dmg;
    s_ehits++;
    g_pl.hitT = 0;
    g_pl.shake = 0.8f;
    s_flash = 0.4f;
    sfx(SFX_HIT);
    e32_log("t=%.1f player hit armor=%.0f", g_time, g_pl.armor);
    (void)fromX; (void)fromZ;
    if (g_pl.armor <= 0) player_die();
}

void game_enemy_fired(int idx) {
    (void)idx;
    s_eshots++;
    sfx(SFX_ESHOT);
}

void game_seeker_blast(int idx) {
    Enemy &e = g_en[idx];
    float d = dist2d(e.x, e.z, g_pl.x, g_pl.z);
    kill_enemy(idx, false);
    if (d < 9) player_hit(45, e.x, e.z);
}

static void gen_cracks(void) {
    s_ncrack = 0;
    int ox = g_w / 2 + (int)(frand2() * 90), oy = g_h / 2 + (int)(frand2() * 60);
    for (int b = 0; b < 9 && s_ncrack < MAX_CRACK; b++) {
        float a = b * (2 * PI_F / 9) + frand2() * 0.3f;
        float x = (float)ox, y = (float)oy;
        for (int seg = 0; seg < 12 && s_ncrack < MAX_CRACK; seg++) {
            float len = 14 + frand() * 30;
            a += frand2() * 0.5f;
            float nx = x + sinf(a) * len, ny = y + cosf(a) * len;
            s_crack[s_ncrack++] = {(int16_t)x, (int16_t)y, (int16_t)nx, (int16_t)ny};
            if (frand() < 0.25f && s_ncrack < MAX_CRACK) {
                float ba = a + (frand() < 0.5f ? 0.8f : -0.8f), bl = 10 + frand() * 25;
                s_crack[s_ncrack++] = {(int16_t)nx, (int16_t)ny, (int16_t)(nx + sinf(ba) * bl), (int16_t)(ny + cosf(ba) * bl)};
            }
            x = nx; y = ny;
            if (x < -10 || y < -10 || x > g_w + 10 || y > g_h + 10) break;
        }
    }
}

static void player_die(void) {
    g_pl.alive = false;
    g_pl.deadT = 0;
    g_pl.lives--;
    g_pl.spd = 0;
    gen_cracks();
    for (int i = 0; i < 60; i++)
        spark(v3(g_pl.x + sinf(g_pl.yaw) * 3, 1.5f, g_pl.z + cosf(g_pl.yaw) * 3), v3(frand2() * 15, frand() * 15, frand2() * 15), 1.0f, rgb(255, 200, 80));
    sfx(SFX_BOOM);
    e32_log("t=%.1f wave=%d player destroyed lives=%d", g_time, g_wave, g_pl.lives);
}

// ---------------------------------------------------------------- waves
static void start_wave(int w) {
    g_wave = w;
    g_skill = skill_for_wave(w);
    s_wave_left = 2 + w + w / 2;
    s_max_sim = w / 2 + 1;
    if (s_max_sim > 4) s_max_sim = 4;
    s_spawn_t = 1.5f;
    char buf[32];
    snprintf(buf, sizeof buf, "WAVE %d", w);
    message(buf, 2.5f);
    if (!g_demo) e32_log("t=%.1f wave %d: %d enemies, %d at once", g_time, w, s_wave_left, s_max_sim);
}

static int alive_enemies(void) {
    int n = 0;
    for (int i = 0; i < MAX_EN; i++) n += g_en[i].alive;
    return n;
}

static void spawn_enemy(void) {
    int slot = -1;
    for (int i = 0; i < MAX_EN; i++)
        if (!g_en[i].alive) { slot = i; break; }
    if (slot < 0) return;
    int kind = EK_HAMMER;
    float r = frand();
    if (g_wave >= 3 && r < 0.22f) kind = EK_SEEKER;
    else if (g_wave >= 2 && r < 0.22f + 0.25f + 0.03f * g_wave) kind = EK_STINGER;
    for (int t = 0; t < 60; t++) {
        // prefer the flanks and rear: out of the player's view
        float a = g_pl.yaw + PI_F + frand2() * (t < 30 ? 1.9f : PI_F);
        float d = kind == EK_SEEKER ? 170 + frand() * 60 : 120 + frand() * 110;
        float x = g_pl.x + sinf(a) * d, z = g_pl.z + cosf(a) * d;
        if (x * x + z * z > (ARENA_R - 20) * (ARENA_R - 20)) continue;
        if (point_blocked(x, z, 6)) continue;
        Enemy &e = g_en[slot];
        memset(&e, 0, sizeof e);
        e.alive = true; e.kind = kind; e.x = x; e.z = z; e.y = kind == EK_SEEKER ? 2 : 0;
        e.yaw = e.tyaw = bearing(x, z, g_pl.x, g_pl.z);
        e.reload = 1.5f + frand() * 1.5f;
        e.aimOff = frand2() * g_skill.aimErr;
        e.lastShell = -1;
        e.orbit = frand() < 0.5f ? 1.0f : -1.0f;
        e.role = ROLE_ANCHOR;
        e.state = -1;
        ai_set_state(e, kind == EK_SEEKER ? AS_ENGAGE : AS_SPAWN);
        if (kind == EK_SEEKER) message("MISSILE APPROACHING", 2.0f);
        s_wave_left--;
        return;
    }
}

static void new_game(bool demo) {
    g_demo = demo;
    memset(g_en, 0, sizeof g_en);
    memset(g_shell, 0, sizeof g_shell);
    memset(s_spark, 0, sizeof s_spark);
    memset(s_debris, 0, sizeof s_debris);
    memset(s_ring, 0, sizeof s_ring);
    memset(g_ai_stats, 0, sizeof g_ai_stats);
    memset(s_kills, 0, sizeof s_kills);
    gen_world();
    memset(&g_pl, 0, sizeof g_pl);
    g_pl.alive = true;
    g_pl.armor = 100;
    g_pl.lives = 3;
    g_pl.nextLife = 25000;
    g_pl.hitT = 99;
    g_time = 0;
    start_wave(demo ? 3 : 1);
}

// ---------------------------------------------------------------- simulation
static void update_shells(float dt) {
    for (int i = 0; i < MAX_SHELL; i++) {
        Shell &s = g_shell[i];
        if (!s.live) continue;
        s.x += s.vx * dt;
        s.z += s.vz * dt;
        s.life -= dt;
        if (s.life <= 0 || s.x * s.x + s.z * s.z > (ARENA_R + 12) * (ARENA_R + 12)) { s.live = false; continue; }
        bool hit = false;
        for (int k = 0; k < g_nobst && !hit; k++) {
            const Obst &o = g_obst[k];
            float r = obst_r_at(o, s.y);
            if (r <= 0) continue;
            float dx = s.x - o.x, dz = s.z - o.z;
            if (dx * dx + dz * dz < r * r) hit = true;
        }
        if (hit) {
            for (int k = 0; k < 14; k++)
                spark(v3(s.x, s.y, s.z), v3(-s.vx * 0.05f + frand2() * 8, frand() * 9, -s.vz * 0.05f + frand2() * 8), 0.4f + frand() * 0.4f,
                      s.owner < 0 ? C_SHELL_P : C_SHELL_E);
            s.live = false;
            continue;
        }
        for (int k = 0; k < MAX_EN; k++) {
            Enemy &e = g_en[k];
            if (!e.alive || k == s.owner || e.state == AS_SPAWN) continue;
            if (enemy_hit_test(e, s.x, s.y, s.z)) {
                if (s.owner >= 0 && !g_demo) e32_log("t=%.1f friendly fire %d -> %d", g_time, s.owner, k);
                kill_enemy(k, s.owner < 0);
                s.live = false;
                break;
            }
        }
        if (!s.live) continue;
        if (s.owner >= 0 && g_pl.alive && dist2d(s.x, s.z, g_pl.x, g_pl.z) < PLAYER_R) {
            player_hit(34, s.x - s.vx, s.z - s.vz);
            for (int k = 0; k < 20; k++) spark(v3(s.x, s.y, s.z), v3(frand2() * 10, frand() * 8, frand2() * 10), 0.5f, C_SHELL_E);
            s.live = false;
        }
    }
}

static void update_effects(float dt) {
    for (int i = 0; i < MAX_SPARK; i++) {
        Spark &s = s_spark[i];
        if (s.life <= 0) continue;
        s.life -= dt;
        s.vy -= 18 * dt;
        s.x += s.vx * dt; s.y += s.vy * dt; s.z += s.vz * dt;
        if (s.y < 0.05f) { s.y = 0.05f; s.vy = -s.vy * 0.3f; s.vx *= 0.6f; s.vz *= 0.6f; }
    }
    for (int i = 0; i < MAX_DEBRIS; i++) {
        Debris &d = s_debris[i];
        if (!d.live) continue;
        d.life -= dt;
        if (d.life <= 0) { d.live = false; continue; }
        d.v.y -= 22 * dt;
        d.p = d.p + d.v * dt;
        for (int k = 0; k < 3; k++) d.a[k] += d.w[k] * dt;
        if (d.p.y < 0.3f) {
            d.p.y = 0.3f; d.v.y = -d.v.y * 0.35f; d.v.x *= 0.6f; d.v.z *= 0.6f;
            for (int k = 0; k < 3; k++) d.w[k] *= 0.6f;
        }
        if (d.life < 1.0f && frand() < 0.3f) spark(d.p, v3(frand2(), 3 + frand() * 3, frand2()), 0.6f, rgb(90, 90, 90)); // smoke
    }
    for (int i = 0; i < MAX_RING; i++) {
        Ring &r = s_ring[i];
        if (!r.live) continue;
        r.life -= dt * 1.1f;
        r.r += dt * 32;
        if (r.life <= 0) r.live = false;
    }
    // volcano
    for (int i = 0; i < NLAVA; i++) {
        Lava &l = s_lava[i];
        if (l.life > 0) {
            l.life -= dt;
            l.ve -= 0.05f * dt;
            l.a += l.va * dt;
            l.e += l.ve * dt;
            if (l.e < s_peak[0].h * 0.7f) l.life = 0;
        } else if (frand() < dt * 3) {
            l.a = s_peak[0].a + frand2() * 0.01f;
            l.e = s_peak[0].h * 0.93f;
            l.va = frand2() * 0.03f;
            l.ve = 0.03f + frand() * 0.04f;
            l.life = 2.5f;
        }
    }
    s_flash = fmaxf(0.0f, s_flash - dt * 2.5f);
    for (int i = 0; i < MAX_EN; i++) {
        const Enemy &e = g_en[i];
        if (!e.alive) continue;
        if (e.kind == EK_SEEKER) { // exhaust
            V3 tail = v3(e.x, e.y, e.z) - v3(sinf(e.yaw), 0, cosf(e.yaw)) * 2.4f;
            for (int k = 0; k < 2; k++) spark(tail, v3(frand2() * 2, frand() * 2, frand2() * 2), 0.35f, rgb(255, 160, 40));
        } else if (e.recoil > 0.7f) { // muzzle flash
            V3 mz = v3(e.x, 1.75f, e.z) + v3(sinf(e.tyaw), 0, cosf(e.tyaw)) * 4.6f;
            for (int k = 0; k < 4; k++) spark(mz, v3(sinf(e.tyaw) * 8 + frand2() * 4, frand() * 3, cosf(e.tyaw) * 8 + frand2() * 4), 0.2f, rgb(255, 220, 120));
        }
    }
}

static void update_player(float dt) {
    Player &p = g_pl;
    p.reload -= dt;
    p.recoil = fmaxf(0.0f, p.recoil - dt * 3);
    p.shake = fmaxf(0.0f, p.shake - dt * 1.5f);
    p.hitT += dt;
    p.bumpT -= dt;
    if (!p.alive) {
        p.deadT += dt;
        return;
    }
    if (p.hitT > 4 && p.armor < 100) p.armor = fminf(100.0f, p.armor + dt * 4);
    float thr = 0, turn = 0;
    bool fire = false;
    bool ap = g_demo;
#ifdef IH_AUTOPLAY
    ap = true;
#endif
    if (ap) {
        autopilot(dt, &thr, &turn, &fire);
    } else {
        uint32_t b = e32_buttons();
        if (b & E32_BTN_UP) thr += 1;
        if (b & E32_BTN_DOWN) thr -= 1;
        if (b & E32_BTN_RIGHT) turn += 1;
        if (b & E32_BTN_LEFT) turn -= 1;
        int ly = e32_axis(E32_AXIS_LY), lx = e32_axis(E32_AXIS_LX);
        if (abs(ly) > 60) thr = -ly / 512.0f;
        if (abs(lx) > 60) turn = lx / 512.0f;
        fire = (b & (E32_BTN_A | E32_BTN_B)) != 0;
        int tx, ty;
        if (e32_touch(&tx, &ty)) fire = true;
    }
    float px = p.x, pz = p.z;
    bool blocked = move_body(&p.x, &p.z, &p.yaw, &p.spd, clampf(thr, -1, 1), turn, 15.0f, 8.0f, 1.35f, PLAYER_R, dt, -1);
    p.vx = (p.x - px) / dt;
    p.vz = (p.z - pz) / dt;
    if (blocked && fabsf(p.spd) > 4 && p.bumpT <= 0) {
        p.bumpT = 0.6f;
        p.shake = fmaxf(p.shake, 0.25f);
        p.spd *= 0.3f;
        sfx(SFX_BUMP);
        if (!g_demo) message("MOVEMENT BLOCKED", 1.0f);
    }
    if (fire && p.reload <= 0) {
        int live = 0;
        for (int i = 0; i < MAX_SHELL; i++) live += g_shell[i].live && g_shell[i].owner == -1;
        if (live < 2) {
            fire_shell(p.x, p.z, 1.45f, p.yaw, -1, PLAYER_SHELL_SPEED);
            p.reload = 0.75f;
            s_pshots++;
            p.recoil = 1.0f;
            sfx(SFX_SHOT);
        }
    }
}

static void sim(float dt) {
    g_time += dt;
    update_player(dt);
    if (g_pl.alive) ai_update(dt);
    update_shells(dt);
    update_effects(dt);
    if (s_msg_t > 0) s_msg_t -= dt;
    if (s_mode_t > 0) s_mode_t -= dt;

    // radar sweep + blips
    s_sweep_prev = s_sweep;
    s_sweep = fmodf(s_sweep + dt * 2.4f, 2 * PI_F);
    for (int i = 0; i < MAX_EN; i++) {
        Enemy &e = g_en[i];
        if (!e.alive) continue;
        float rel = wrap_pi(bearing(g_pl.x, g_pl.z, e.x, e.z) - g_pl.yaw);
        float ra = rel < 0 ? rel + 2 * PI_F : rel;
        bool crossed = s_sweep >= s_sweep_prev ? (ra >= s_sweep_prev && ra < s_sweep) : (ra >= s_sweep_prev || ra < s_sweep);
        float d = dist2d(g_pl.x, g_pl.z, e.x, e.z);
        if (crossed && d < 300) {
            e.blip = 1;
            e.blipX = sinf(rel) * d;
            e.blipY = cosf(rel) * d;
            if (s_state == GS_PLAY) sfx(SFX_PING);
        }
    }

    // player death -> respawn or game over
    if (!g_pl.alive && g_pl.deadT > 3.2f) {
        if (g_pl.lives > 0) {
            g_pl.alive = true;
            g_pl.armor = 100;
            g_pl.hitT = 99;
            // clear the field; the enemies come back from the edges
            for (int i = 0; i < MAX_EN; i++)
                if (g_en[i].alive) { g_en[i].alive = false; s_wave_left++; }
            for (int i = 0; i < MAX_SHELL; i++) g_shell[i].live = false;
            s_spawn_t = 2.0f;
            message("READY", 1.5f);
        } else if (s_state == GS_PLAY) {
            s_state = GS_GAMEOVER;
            s_stateT = 0;
            e32_log("GAME OVER score=%d wave=%d kills: hammer=%d stinger=%d seeker=%d", g_pl.score, g_wave, s_kills[0], s_kills[1], s_kills[2]);
            if (g_pl.score > s_hi) {
                s_hi = g_pl.score;
                e32_file_write("hiscore", &s_hi, sizeof s_hi);
            }
        }
    }

    // spawning and wave progress
    if (g_pl.alive) {
        s_spawn_t -= dt;
        int alive = alive_enemies();
        if (s_wave_left > 0 && alive < s_max_sim && s_spawn_t <= 0) {
            spawn_enemy();
            s_spawn_t = 2.5f + frand() * 2.0f;
        }
        if (s_wave_left <= 0 && alive == 0) {
            if (s_clear_t <= 0) {
                s_clear_t = 3.0f;
                add_score(500 * g_wave);
                message("WAVE CLEARED", 2.8f);
                sfx(SFX_WAVE);
                if (!g_demo) e32_log("t=%.1f wave %d cleared score=%d", g_time, g_wave, g_pl.score);
            }
            s_clear_t -= dt;
            if (s_clear_t <= 0) {
                g_pl.armor = 100;
                start_wave(g_demo && g_wave >= 6 ? 3 : g_wave + 1);
            }
        }
    }
}

// ---------------------------------------------------------------- rendering
static float peak_h(float a) {
    float h = 0;
    for (int i = 0; i < NPEAK; i++) {
        float d = fabsf(wrap_pi(a - s_peak[i].a));
        if (d >= s_peak[i].w) continue;
        float v = s_peak[i].h * (1 - d / s_peak[i].w);
        if (i == 0) v = fminf(v, s_peak[0].h * 0.93f); // volcano crater
        if (v > h) h = v;
    }
    return h;
}

static inline int ang_to_x(float a, bool *ok) {
    float d = wrap_pi(a - g_cam.yaw);
    *ok = fabsf(d) < 1.2f;
    return (int)(g_cam.cx + g_cam.f * tanf(d));
}

static void draw_background(void) {
    int hz = (int)g_cam.horizon;
    uint16_t sky_top = rgb(0, 0, 6), sky_hz = rgb(0, 34, 26), gnd_hz = rgb(0, 20, 8), gnd_near = rgb(0, 6, 2);
    if (g_render_mode == 1) { sky_hz = rgb(0, 12, 8); gnd_hz = rgb(0, 6, 2); gnd_near = 0; }
    int flash = (int)(s_flash * 200);
    for (int y = 0; y < g_h; y++) {
        uint16_t c;
        if (y < hz) c = mixc(sky_top, sky_hz, clampf(256 - (hz - y) * 2.2f, 0, 256));
        else c = mixc(gnd_hz, gnd_near, clampf((y - hz) * 2.0f, 0, 256));
        if (flash) c = mixc(c, rgb(255, 170, 60), flash / 3);
        uint16_t *row = g_fb + y * g_w;
        for (int x = 0; x < g_w; x++) row[x] = c;
    }
    // stars
    for (int i = 0; i < NSTAR; i++) {
        bool ok;
        int x = ang_to_x(s_star[i][0], &ok);
        int y = hz - (int)(g_cam.f * s_star[i][1]);
        if (!ok || (unsigned)x >= (unsigned)g_w || (unsigned)y >= (unsigned)g_h) continue;
        g_fb[y * g_w + x] = (i & 3) ? rgb(120, 150, 130) : rgb(220, 255, 230);
    }
    // crescent moon
    {
        bool ok;
        int x = ang_to_x(2.4f, &ok), y = hz - (int)(g_cam.f * 0.34f);
        if (ok && x > -30 && x < g_w + 30) {
            gfx_fill_circle2d(x, y, 15, rgb(190, 255, 200));
            int yy = y - 4; // carve the crescent with the sky colour of that height
            gfx_fill_circle2d(x + 7, yy, 14, mixc(sky_top, sky_hz, (int)clampf(256 - (hz - yy) * 2.2f, 0, 256)));
        }
    }
    // mountain silhouettes (filled per column)
    uint16_t fill = g_render_mode == 1 ? 0 : C_MTN;
    for (int x = 0; x < g_w; x++) {
        float a = g_cam.yaw + atanf((x - g_cam.cx) / g_cam.f);
        float h = peak_h(a);
        if (h <= 0) continue;
        int top = hz - (int)(g_cam.f * h);
        if (top < 0) top = 0;
        for (int y = top; y < hz && y < g_h; y++) g_fb[y * g_w + x] = fill;
    }
    // mountain edges, wireframe style (every peak, even the ones behind)
    for (int i = 0; i < NPEAK; i++) {
        const Peak &p = s_peak[i];
        bool o1, o2, o3;
        int xl = ang_to_x(p.a - p.w, &o1), xa = ang_to_x(p.a, &o2), xr = ang_to_x(p.a + p.w, &o3);
        if (!o1 && !o2 && !o3) continue;
        float ph = p.h;
        int ya = hz - (int)(g_cam.f * ph);
        uint16_t c = i == 0 ? rgb(60, 200, 90) : C_MTN_EDGE;
        if (i == 0) {
            float t = 0.93f; // crater rim
            int xl2 = ang_to_x(p.a - p.w * (1 - t), &o1), xr2 = ang_to_x(p.a + p.w * (1 - t), &o3);
            int yc = hz - (int)(g_cam.f * ph * t);
            gfx_line2d(xl, hz, xl2, yc, c);
            gfx_line2d(xl2, yc, xr2, yc, c);
            gfx_line2d(xr2, yc, xr, hz, c);
        } else {
            if (!(o1 && o2 && o3) && fabsf(wrap_pi(p.a - g_cam.yaw)) > 1.1f) continue;
            gfx_line2d(xl, hz, xa, ya, c);
            gfx_line2d(xa, ya, xr, hz, c);
        }
    }
    // lava from the volcano
    for (int i = 0; i < NLAVA; i++) {
        const Lava &l = s_lava[i];
        if (l.life <= 0) continue;
        bool ok;
        int x = ang_to_x(l.a, &ok), y = hz - (int)(g_cam.f * l.e);
        if (!ok) continue;
        uint16_t c = mixc(rgb(255, 80, 0), rgb(255, 230, 90), (int)(l.life * 100));
        for (int dy = 0; dy < 2; dy++)
            for (int dx = 0; dx < 2; dx++)
                if ((unsigned)(x + dx) < (unsigned)g_w && (unsigned)(y + dy) < (unsigned)g_h) g_fb[(y + dy) * g_w + x + dx] = c;
    }
    // horizon line
    if (hz >= 0 && hz < g_h) {
        uint16_t *row = g_fb + hz * g_w;
        for (int x = 0; x < g_w; x++) row[x] = C_MTN_EDGE;
    }
}

static void draw_grid(void) {
    const float S = 30, R = 240;
    float x0 = floorf((g_pl.x - R) / S) * S, z0 = floorf((g_pl.z - R) / S) * S;
    for (float gx = x0; gx <= g_pl.x + R; gx += S) gfx_line_w(v3(gx, 0, g_pl.z - R), v3(gx, 0, g_pl.z + R), C_GRID, L_FOG);
    for (float gz = z0; gz <= g_pl.z + R; gz += S) gfx_line_w(v3(g_pl.x - R, 0, gz), v3(g_pl.x + R, 0, gz), C_GRID, L_FOG);
}

static void draw_obstacles(void) {
    for (int i = 0; i < g_nobst; i++) {
        const Obst &o = g_obst[i];
        float dx = o.x - g_cam.x, dz = o.z - g_cam.z;
        if (dx * dx + dz * dz > g_fog_end * g_fog_end) continue;
        Mat3 r = mat_yaw(o.yaw);
        V3 p = v3(o.x, 0, o.z);
        switch (o.kind) {
        case OB_PYRAMID: gfx_mesh(&m_pyr, p, r, o.s, C_OB_EDGE, C_OB_FACE, 0); break;
        case OB_BLOCK: {
            Mat3 rs = r; // non-uniform height: scale the y column
            rs.m[1] *= o.h / (2 * o.s); rs.m[4] *= o.h / (2 * o.s); rs.m[7] *= o.h / (2 * o.s);
            gfx_mesh(&m_block, p, rs, o.s, C_OB_EDGE, C_OB_FACE, 0);
            break;
        }
        case OB_OBELISK: gfx_mesh(&m_obelisk, p, r, o.s, C_OB_EDGE, C_OB_FACE, 0); break;
        case OB_PYLON: gfx_mesh(&m_obelisk, p, r, o.s, rgb(150, 60, 40), rgb(60, 14, 8), 0); break;
        }
    }
}

static void draw_enemies(void) {
    for (int i = 0; i < MAX_EN; i++) {
        const Enemy &e = g_en[i];
        if (!e.alive) continue;
        V3 p = v3(e.x, e.y, e.z);
        int flags = 0;
        uint16_t edge = e.kind == EK_SEEKER ? C_SEEK : (e.kind == EK_STINGER ? C_STING : C_EDGE);
        uint16_t face = shade(edge, g_render_mode == 2 ? 150 : 95);
        if (e.state == AS_SPAWN) { // materialising: flickering wireframe
            if (frand() < 0.35f) continue;
            flags = MESH_WIRE;
            edge = mixc(rgb(255, 255, 255), edge, (int)(e.stateT * 190));
        }
        Mat3 hr = mat_yaw(e.yaw);
        if (e.kind == EK_SEEKER) {
            Mat3 r = mat_ypr(e.yaw, 0, e.age * 7);
            gfx_mesh(&m_seeker, p, r, 1.0f, edge, face, flags);
            continue;
        }
        Mat3 tr = mat_yaw(e.tyaw);
        if (e.kind == EK_HAMMER) {
            gfx_mesh(&m_hull, p, hr, 1, edge, face, flags);
            gfx_mesh(&m_trackL, p, hr, 1, edge, face, flags);
            gfx_mesh(&m_trackR, p, hr, 1, edge, face, flags);
            V3 tp = p + mat_mul(hr, v3(0, 0, -0.4f));
            gfx_mesh(&m_turret, tp, tr, 1, edge, face, flags);
            gfx_mesh(&m_barrel, tp + mat_mul(tr, v3(0, 0, -e.recoil * 0.8f)), tr, 1, edge, face, flags);
        } else {
            gfx_mesh(&m_sting, p, hr, 1, edge, face, flags);
            gfx_mesh(&m_sting_tur, p, tr, 1, edge, face, flags);
        }
    }
}

static void draw_effects(void) {
    for (int i = 0; i < MAX_SHELL; i++) {
        const Shell &s = g_shell[i];
        if (!s.live) continue;
        uint16_t c = s.owner < 0 ? C_SHELL_P : C_SHELL_E;
        float yaw = atan2f(s.vx, s.vz);
        V3 p = v3(s.x, s.y, s.z);
        gfx_mesh(&m_shell, p, mat_yaw(yaw), 1.0f, c, shade(c, 160), 0);
        gfx_line_w(p, p - v3(s.vx, 0, s.vz) * 0.06f, shade(c, 160), L_Z | L_GLOW); // tracer
    }
    for (int i = 0; i < MAX_DEBRIS; i++) {
        const Debris &d = s_debris[i];
        if (!d.live) continue;
        uint16_t c = d.life < 1 ? shade(d.col, (int)(d.life * 256)) : d.col;
        gfx_mesh(d.m, d.p, mat_ypr(d.a[0], d.a[1], d.a[2]), d.scale, c, shade(c, 70), 0);
    }
    for (int i = 0; i < MAX_RING; i++) {
        const Ring &r = s_ring[i];
        if (!r.live) continue;
        uint16_t c = shade(r.col, (int)(r.life * 256));
        V3 prev = v3(r.x + r.r, 0.15f, r.z);
        for (int k = 1; k <= 24; k++) {
            float a = k * (2 * PI_F / 24);
            V3 cur = v3(r.x + cosf(a) * r.r, 0.15f, r.z + sinf(a) * r.r);
            gfx_line_w(prev, cur, c, L_Z | L_FOG);
            prev = cur;
        }
    }
    for (int i = 0; i < MAX_SPARK; i++) {
        const Spark &s = s_spark[i];
        if (s.life <= 0) continue;
        V3 c = gfx_to_cam(v3(s.x, s.y, s.z));
        if (c.z < NEAR_Z) continue;
        int k = (int)(256 * s.life / s.max);
        gfx_dot(c, shade(s.col, 80 + k * 2 / 3), c.z < 25 ? 2 : 1, L_Z | L_FOG);
    }
}

static void draw_death_overlay(void) {
    float t = g_pl.deadT;
    // static noise, then the cracked screen
    int n = (int)(9000 * fmaxf(0.0f, 1.0f - t * 0.6f)) + 600;
    for (int i = 0; i < n; i++) {
        uint32_t r = e32_random();
        int x = r % g_w, y = (r >> 12) % g_h;
        int v = (r >> 24) & 255;
        g_fb[y * g_w + x] = rgb(v / 2, v, v / 2);
    }
    uint16_t cc = rgb(200, 255, 210);
    for (int i = 0; i < s_ncrack; i++) {
        gfx_line2d(s_crack[i].x0, s_crack[i].y0, s_crack[i].x1, s_crack[i].y1, cc);
        gfx_line2d(s_crack[i].x0 + 1, s_crack[i].y0, s_crack[i].x1 + 1, s_crack[i].y1, shade(cc, 120));
    }
}

static void render_world(void) {
    Player &p = g_pl;
    float sh = p.shake;
    float ox = sh > 0 ? frand2() * sh * 6 : 0, oy = sh > 0 ? frand2() * sh * 5 : 0;
    float pitch = -p.recoil * 0.035f + (p.alive ? 0 : fminf(0.25f, p.deadT * 0.2f));
    float bob = sinf(g_time * 9.0f) * fabsf(p.spd) * 0.004f;
    gfx_camera(p.x, 2.3f + bob, p.z, p.yaw, pitch, 64.0f, ox, oy);
    g_tris_drawn = g_lines_drawn = 0;
    draw_background();
    gfx_clear_z();
    draw_grid();
    draw_obstacles();
    draw_enemies();
    draw_effects();
    if (!p.alive) draw_death_overlay();
    gfx_present();
}

// ---------------------------------------------------------------- HUD (drawn with e32 calls over the 3D view)
static void text_c(int y, const char *s, uint16_t c, int scale) {
    e32_draw_text((g_w - e32_text_width(s, scale)) / 2, y, s, c, E32_NO_BG, scale);
}

static void draw_radar(void) {
    int cx = g_w / 2, cy = 40, R = 32;
    float range = 300;
    e32_fill_circle(cx, cy, R, E32_RGB(0, 18, 8));
    e32_draw_circle(cx, cy, R, C_HUD);
    e32_draw_circle(cx, cy, R / 2, C_HUD_DIM);
    // view cone
    float half = atanf((g_w * 0.5f) / g_cam.f);
    e32_draw_line(cx, cy, cx + (int)(sinf(-half) * R), cy - (int)(cosf(-half) * R), C_HUD_DIM);
    e32_draw_line(cx, cy, cx + (int)(sinf(half) * R), cy - (int)(cosf(half) * R), C_HUD_DIM);
    // obstacles in range
    for (int i = 0; i < g_nobst; i++) {
        const Obst &o = g_obst[i];
        float dx = o.x - g_pl.x, dz = o.z - g_pl.z;
        float d2 = dx * dx + dz * dz;
        if (d2 > range * range) continue;
        float rel = wrap_pi(atan2f(dx, dz) - g_pl.yaw), d = sqrtf(d2) / range * R;
        e32_draw_pixel(cx + (int)(sinf(rel) * d), cy - (int)(cosf(rel) * d), o.kind == OB_PYLON ? E32_RGB(120, 40, 30) : C_HUD_DIM);
    }
    // sweep
    e32_draw_line(cx, cy, cx + (int)(sinf(s_sweep) * R), cy - (int)(cosf(s_sweep) * R), C_HUD);
    for (int i = 0; i < MAX_EN; i++) {
        const Enemy &e = g_en[i];
        if (!e.alive || e.blip <= 0.02f) continue;
        int x = cx + (int)(e.blipX / range * R), y = cy - (int)(e.blipY / range * R);
        uint16_t c = shade(e.kind == EK_SEEKER ? E32_RGB(255, 210, 40) : E32_RGB(255, 60, 40), (int)(e.blip * 256));
        e32_fill_rect(x - 1, y - 1, 3, 3, c);
    }
    e32_fill_rect(cx - 1, cy - 1, 3, 3, C_HUD);
}

static void draw_heading(void) {
    int cx = g_w / 2, y = 78;
    float hd = g_pl.yaw * 180 / PI_F;
    for (int d = -60; d <= 60; d += 5) {
        float deg = floorf(hd / 5) * 5 + d;
        int x = cx + (int)((deg - hd) * 1.6f);
        if (x < cx - 90 || x > cx + 90) continue;
        int nd = ((int)deg % 360 + 360) % 360;
        int len = nd % 15 == 0 ? 5 : 2;
        e32_draw_line(x, y, x, y + len, C_HUD_DIM);
        if (nd % 90 == 0) {
            const char *lab = nd == 0 ? "N" : nd == 90 ? "E" : nd == 180 ? "S" : "W";
            e32_draw_text(x - 2, y + 7, lab, C_HUD, E32_NO_BG, 1);
        }
    }
    e32_draw_line(cx, y - 3, cx, y + 6, C_HUD);
}

static int locked_enemy(void) {
    for (int i = 0; i < MAX_EN; i++) {
        const Enemy &e = g_en[i];
        if (!e.alive || e.state == AS_SPAWN) continue;
        float d = dist2d(g_pl.x, g_pl.z, e.x, e.z);
        if (d > SHELL_RANGE) continue;
        float err = fabsf(wrap_pi(bearing(g_pl.x, g_pl.z, e.x, e.z) - g_pl.yaw));
        if (err < atanf(g_kind[e.kind].r / fmaxf(d, 1.0f)) && los_clear(g_pl.x, g_pl.z, e.x, e.z, 1.5f)) return i;
    }
    return -1;
}

static void draw_reticle(bool lock) {
    int cx = (int)g_cam.cx, cy = (int)g_cam.cy;
    uint16_t c = lock ? C_WARN : C_HUD;
    int w = lock ? 34 : 40, gap = lock ? 26 : 32;
    e32_draw_line(cx, cy - gap - 34, cx, cy - gap, c);
    e32_draw_line(cx, cy + gap, cx, cy + gap + 34, c);
    e32_draw_line(cx - w, cy - gap, cx + w, cy - gap, c);
    e32_draw_line(cx - w, cy - gap, cx - w, cy - gap + 8, c);
    e32_draw_line(cx + w, cy - gap, cx + w, cy - gap + 8, c);
    e32_draw_line(cx - w, cy + gap, cx + w, cy + gap, c);
    e32_draw_line(cx - w, cy + gap, cx - w, cy + gap - 8, c);
    e32_draw_line(cx + w, cy + gap, cx + w, cy + gap - 8, c);
    if (lock) { e32_draw_line(cx - 6, cy, cx + 6, cy, c); e32_draw_line(cx, cy - 6, cx, cy + 6, c); }
}

static void draw_hud(void) {
    char buf[48];
    snprintf(buf, sizeof buf, "SCORE %6d", g_pl.score);
    e32_draw_text(8, 6, buf, C_HUD, E32_NO_BG, 1);
    snprintf(buf, sizeof buf, "WAVE %d", g_wave);
    e32_draw_text(8, 17, buf, C_HUD_DIM, E32_NO_BG, 1);
    snprintf(buf, sizeof buf, "HI %6d", s_hi > g_pl.score ? s_hi : g_pl.score);
    e32_draw_text(g_w - 8 - e32_text_width(buf, 1), 6, buf, C_HUD, E32_NO_BG, 1);
    for (int i = 0; i < g_pl.lives && i < 6; i++) { // reserve tanks
        int x = g_w - 20 - i * 16, y = 19;
        e32_draw_rect(x, y + 3, 12, 4, C_HUD_DIM);
        e32_draw_rect(x + 3, y, 6, 3, C_HUD_DIM);
        e32_draw_line(x + 9, y + 1, x + 14, y + 1, C_HUD_DIM);
    }
    draw_radar();
    draw_heading();
    int lock = g_pl.alive ? locked_enemy() : -1;
    if (g_pl.alive) draw_reticle(lock >= 0);
    // armour + gun
    int by = g_h - 16;
    e32_draw_text(8, by, "ARMOR", C_HUD_DIM, E32_NO_BG, 1);
    e32_draw_rect(42, by - 1, 82, 9, C_HUD_DIM);
    uint16_t ac = g_pl.armor > 50 ? C_HUD : (g_pl.armor > 25 ? E32_YELLOW : C_WARN);
    e32_fill_rect(43, by, (int)(80 * fmaxf(0.0f, g_pl.armor) / 100), 7, ac);
    bool ready = g_pl.reload <= 0;
    e32_draw_text(g_w - 98, by, ready ? "GUN READY" : "LOADING", ready ? C_HUD : C_HUD_DIM, E32_NO_BG, 1);
    if (!ready) e32_fill_rect(g_w - 98, by + 9, (int)(54 * (1 - g_pl.reload / 0.75f)), 2, C_HUD_DIM);

    // warnings: the nearest threat, where it is
    if (g_pl.alive && s_state == GS_PLAY) {
        const char *warn = NULL;
        float bestd = 1e9f;
        for (int i = 0; i < MAX_EN; i++) {
            const Enemy &e = g_en[i];
            if (!e.alive || e.state == AS_SPAWN) continue;
            float d = dist2d(g_pl.x, g_pl.z, e.x, e.z);
            if (d > 200 || d > bestd) continue;
            bestd = d;
            float rel = wrap_pi(bearing(g_pl.x, g_pl.z, e.x, e.z) - g_pl.yaw);
            if (fabsf(rel) < 0.55f) warn = e.kind == EK_SEEKER ? "MISSILE AHEAD" : "ENEMY IN RANGE";
            else if (fabsf(rel) > 2.4f) warn = "ENEMY TO REAR";
            else warn = rel < 0 ? "ENEMY TO LEFT" : "ENEMY TO RIGHT";
        }
        bool blink = ((int)(g_time * 4) & 1) == 0;
        if (warn && blink && lock < 0) text_c(98, warn, C_WARN, 1);
        if (lock >= 0) text_c(98, "TARGET LOCKED", C_WARN, 1);
    }
    if (s_msg_t > 0) text_c(g_h / 2 + 76, s_msg, C_HUD, 2);
    if (s_mode_t > 0) {
        static const char *names[] = {"PHOSPHOR", "VECTOR", "SOLID"};
        snprintf(buf, sizeof buf, "STYLE: %s", names[g_render_mode]);
        text_c(g_h - 34, buf, C_HUD, 1);
    }
    if (g_pl.alive && g_pl.hitT < 0.35f) { // hit: red frame
        e32_draw_rect(0, 0, g_w, g_h, C_WARN);
        e32_draw_rect(1, 1, g_w - 2, g_h - 2, C_WARN);
    }
}

static void draw_title(void) {
    int y = 44;
    const char *t = "IRON HORIZON";
    int w = e32_text_width(t, 5);
    e32_draw_text((g_w - w) / 2 + 3, y + 3, t, E32_RGB(0, 50, 20), E32_NO_BG, 5);
    e32_draw_text((g_w - w) / 2, y, t, E32_RGB(90, 255, 120), E32_NO_BG, 5);
    text_c(y + 46, "A VECTOR TANK BATTLE", C_HUD, 1);
    char buf[40];
    snprintf(buf, sizeof buf, "HI SCORE %d", s_hi);
    text_c(y + 62, buf, C_HUD_DIM, 1);
    if (((int)(g_time * 2.5f) & 1) == 0) text_c(g_h - 70, "PRESS START OR FIRE", E32_WHITE, 2);
    text_c(g_h - 40, "DRIVE: UP/DOWN  TURN: LEFT/RIGHT  FIRE: A", C_HUD_DIM, 1);
    text_c(g_h - 28, "SELECT: RENDER STYLE   START: PAUSE", C_HUD_DIM, 1);
}

// ---------------------------------------------------------------- app
void app_init(void) {
#ifdef IH_SEED
    e32_random_seed(IH_SEED);
#endif
    gfx_init();
    C_EDGE = rgb(80, 255, 110);
    C_OB_EDGE = rgb(40, 210, 90); C_OB_FACE = rgb(10, 80, 36);
    C_STING = rgb(110, 255, 230); C_SEEK = rgb(255, 215, 70);
    C_SHELL_P = rgb(200, 255, 200); C_SHELL_E = rgb(255, 120, 60);
    C_GRID = rgb(0, 110, 50); C_MTN = rgb(0, 22, 12); C_MTN_EDGE = rgb(30, 160, 70);
    C_HUD = E32_RGB(90, 255, 120); C_HUD_DIM = E32_RGB(30, 120, 60); C_WARN = E32_RGB(255, 70, 50);
    build_meshes();
    gen_sounds();
    if (e32_file_read("hiscore", &s_hi, sizeof s_hi) != (int32_t)sizeof s_hi) s_hi = 10000;
#if defined(IH_SHOWCASE)
    // fixed scene for screenshots: one of each enemy in front of the camera, and an explosion
    new_game(false);
    s_state = GS_PAUSE;
    g_render_mode = IH_SHOWCASE;
    g_nobst = 40;
    add_obst(OB_PYRAMID, -26, 52, 7, 11.2f);
    add_obst(OB_BLOCK, 22, 44, 4, 9);
    add_obst(OB_OBELISK, 4, 70, 1.3f, 13);
    const int kinds[3] = {EK_HAMMER, EK_STINGER, EK_SEEKER};
    const float pos[3][3] = {{-5, 0, 17}, {8, 0, 26}, {-1, 3, 34}};
    for (int i = 0; i < 3; i++) {
        Enemy &e = g_en[i];
        memset(&e, 0, sizeof e);
        e.alive = true; e.kind = kinds[i]; e.x = pos[i][0]; e.y = pos[i][1]; e.z = pos[i][2];
        e.yaw = 2.3f + i; e.tyaw = PI_F + 0.25f; e.state = AS_ENGAGE; e.age = 1;
    }
    explode(30, 1.2f, 90, 1.3f, C_EDGE);
    g_pl.shake = 0;
    s_flash = 0;
#elif defined(IH_AUTOPLAY)
    new_game(false);
    s_state = GS_PLAY;
    e32_log("IRON HORIZON autoplay test, screen %dx%d", g_w, g_h);
#else
    new_game(true);
    s_state = GS_TITLE;
#endif
}

void app_frame(uint32_t dt_ms) {
    uint32_t t0 = e32_micros();
    float dt = clampf(dt_ms / 1000.0f, 0.0f, 0.05f);
#ifdef IH_AUTOPLAY
    dt = 1.0f / 60.0f; // deterministic steps for the test
#endif
    uint32_t pressed = e32_buttons_pressed();
    if (pressed & E32_BTN_SELECT) { g_render_mode = (g_render_mode + 1) % 3; s_mode_t = 1.5f; }
    s_stateT += dt;
    switch (s_state) {
    case GS_TITLE: {
        int tx, ty;
        bool touch = e32_touch(&tx, &ty);
        if (s_stateT > 0.5f && ((pressed & (E32_BTN_START | E32_BTN_A | E32_BTN_B)) || touch)) {
            new_game(false);
            s_state = GS_PLAY;
            s_stateT = 0;
            break;
        }
        // attract mode: the autopilot fights; restart the demo every 60 s
        sim(dt);
        if (s_stateT > 60) { new_game(true); s_stateT = 0; }
        break;
    }
    case GS_PLAY:
        if (pressed & (E32_BTN_START | E32_BTN_MENU)) { s_state = GS_PAUSE; break; }
        sim(dt);
        break;
    case GS_PAUSE:
#ifdef IH_SHOWCASE
        g_time += dt;
        update_effects(dt);
        break;
#endif
        if (pressed & (E32_BTN_START | E32_BTN_A)) s_state = GS_PLAY;
        break;
    case GS_GAMEOVER:
        sim(dt);
#ifdef IH_AUTOPLAY
        if (s_stateT > 3) { new_game(false); s_state = GS_PLAY; s_stateT = 0; }
#else
        if (s_stateT > 5 || (s_stateT > 1.5f && (pressed & (E32_BTN_START | E32_BTN_A)))) {
            new_game(true);
            s_state = GS_TITLE;
            s_stateT = 0;
        }
#endif
        break;
    }

    render_world();
    if (s_state == GS_TITLE) {
        draw_title();
    } else {
        draw_hud();
#ifndef IH_SHOWCASE
        if (s_state == GS_PAUSE) text_c(g_h / 2 - 8, "PAUSED", E32_WHITE, 3);
#endif
        if (s_state == GS_GAMEOVER) {
            text_c(g_h / 2 - 20, "GAME OVER", C_WARN, 4);
            char buf[40];
            snprintf(buf, sizeof buf, "SCORE %d", g_pl.score);
            text_c(g_h / 2 + 22, buf, C_HUD, 2);
        }
    }

    s_prof_us += e32_micros() - t0;
    if (++s_prof_n == 600) {
        e32_log("t=%.1f frame cpu %.2f ms avg (tris %d, lines %d) ai: engage=%d flank=%d evade=%d cover=%d unstick=%d "
                "shots: player=%d enemy=%d enemy_hits=%d",
                g_time, s_prof_us / 600.0f / 1000.0f, g_tris_drawn, g_lines_drawn, g_ai_stats[AS_ENGAGE], g_ai_stats[AS_FLANK],
                g_ai_stats[AS_EVADE], g_ai_stats[AS_COVER], g_ai_stats[AS_UNSTICK], s_pshots, s_eshots, s_ehits);
        s_prof_us = 0;
        s_prof_n = 0;
    }
}
