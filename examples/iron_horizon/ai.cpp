// ai.cpp - movement, line of sight and the enemy AI for IRON HORIZON.
//
// Strategy, in layers:
//   Director (squad level, every 1.2 s): the enemy nearest the player is the ANCHOR and fights
//     head on; the others become FLANKERS and drive to points beside and behind the player
//     (the side they are already on), then close in. While the player aims at one enemy, the
//     others press in (g_pinch), so turning to face one threat exposes your back to another.
//   Per enemy:
//     ENGAGE  keep the kind's preferred range: close in, back off while facing the player, or
//             orbit (strafe) around it; with no line of sight it drives around obstacles.
//     FLANK   reach the assigned flank point, firing on the way when it has a shot.
//     EVADE   dodge sideways from a shell it sees coming, or when the player has held it in
//             the sights for longer than its reaction time.
//     COVER   shoot and scoot: after firing (or when aimed at while reloading) it hides on the
//             far side of an obstacle until reloaded, then comes back out to engage.
//     UNSTICK back up and turn when it has not moved for a while.
//   Gunnery: the turret turns independently of the hull at a limited rate and aims at the
//   intercept point (lead targeting); it holds fire without line of sight or when another
//   enemy is in the line of fire. Seekers (missiles) weave toward the player, harder when
//   they are in the player's sights.
// Difficulty (reaction time, aim error, turret speed, reload, how often they dodge or hide)
// grows with the wave number (skill_for_wave).
#include "game.h"
#include "e32.h"

const KindInfo g_kind[EK_COUNT] = {
    // maxF maxR turn  reload pref   r    h    score turretK
    {  9.5f, 6.0f, 1.0f, 3.2f, 95.0f, 3.2f, 2.6f, 1000, 1.0f },  // HAMMER: heavy tank
    { 17.0f, 10.f, 1.9f, 1.9f, 58.0f, 2.8f, 1.9f, 2000, 1.6f },  // STINGER: fast raider
    { 27.0f, 0.0f, 2.4f, 0.0f, 0.0f,  1.6f, 3.6f, 1500, 0.0f },  // SEEKER: guided missile
};

int g_ai_stats[AS_COUNT];
int g_pinch = -1;

float wrap_pi(float a) {
    while (a > PI_F) a -= 2 * PI_F;
    while (a < -PI_F) a += 2 * PI_F;
    return a;
}
float frand(void) { return (e32_random() >> 8) * (1.0f / 16777216.0f); }
float frand2(void) { return frand() * 2.0f - 1.0f; }

Skill skill_for_wave(int w) {
    float k = clampf((w - 1) / 7.0f, 0.0f, 1.0f);
    Skill s;
    s.react = 0.75f - 0.55f * k;
    s.aimErr = 0.070f - 0.058f * k;
    s.turretRate = 0.8f + 1.1f * k;
    s.reloadK = 1.0f - 0.3f * k;
    s.evadeChance = 0.25f + 0.6f * k;
    s.coverChance = 0.25f + 0.55f * k;
    s.flank = w >= 2;
#ifdef IH_DUMB_AI // baseline for measuring the tactics: no squad play, dodging, cover or lead
    s.flank = false; s.evadeChance = 0; s.coverChance = 0; s.react = 99;
#endif
    return s;
}

float obst_r_at(const Obst &o, float y) {
    if (y >= o.h) return 0;
    if (o.kind == OB_PYRAMID) return o.r * (1.0f - y / o.h);
    return o.r;
}

// Hit test against the enemy's real shape: an oriented box for tanks, a sphere for seekers.
bool enemy_hit_test(const Enemy &e, float x, float y, float z) {
    const KindInfo &k = g_kind[e.kind];
    float dx = x - e.x, dz = z - e.z;
    if (e.kind == EK_SEEKER) return dx * dx + dz * dz + (y - e.y) * (y - e.y) < k.r * k.r * 1.6f;
    if (y > k.h + 0.3f) return false;
    float c = cosf(e.yaw), s = sinf(e.yaw);
    float lx = dx * c - dz * s, lz = dx * s + dz * c; // right, forward
    float hw = e.kind == EK_HAMMER ? 2.2f : 1.9f, hl = e.kind == EK_HAMMER ? 3.4f : 3.6f;
    return fabsf(lx) < hw + 0.3f && fabsf(lz) < hl + 0.3f;
}

bool los_clear(float x0, float z0, float x1, float z1, float y) {
    float dx = x1 - x0, dz = z1 - z0, len2 = dx * dx + dz * dz;
    if (len2 < 1e-4f) return true;
    for (int i = 0; i < g_nobst; i++) {
        const Obst &o = g_obst[i];
        float r = obst_r_at(o, y);
        if (r <= 0) continue;
        float t = clampf(((o.x - x0) * dx + (o.z - z0) * dz) / len2, 0.0f, 1.0f);
        float px = x0 + dx * t - o.x, pz = z0 + dz * t - o.z;
        if (px * px + pz * pz < r * r) return false;
    }
    return true;
}

bool point_blocked(float x, float z, float rad) {
    for (int i = 0; i < g_nobst; i++) {
        const Obst &o = g_obst[i];
        float rr = o.r + rad;
        float dx = x - o.x, dz = z - o.z;
        if (dx * dx + dz * dz < rr * rr) return true;
    }
    return false;
}

float steer_avoid(float x, float z, float des, float look, float selfR, int self) {
    for (int it = 0; it < 3; it++) {
        float dx = sinf(des), dz = cosf(des);
        float best = 1e9f, bx = 0, bz = 0, br = 0;
        bool hit = false;
        auto test = [&](float ox, float oz, float r) {
            float rx = ox - x, rz = oz - z;
            if (fabsf(rx) > look + r + 8 || fabsf(rz) > look + r + 8) return;
            float proj = rx * dx + rz * dz;
            if (proj < 0 || proj > look + r) return;
            float lat = rx * dz - rz * dx;
            float need = r + selfR + 1.8f;
            if (fabsf(lat) >= need) return;
            if (proj < best) { best = proj; bx = rx; bz = rz; br = need; hit = true; }
        };
        for (int i = 0; i < g_nobst; i++) test(g_obst[i].x, g_obst[i].z, g_obst[i].r);
        for (int i = 0; i < MAX_EN; i++) {
            const Enemy &e = g_en[i];
            if (!e.alive || i == self || e.kind == EK_SEEKER) continue;
            test(e.x, e.z, g_kind[e.kind].r);
        }
        if (self >= 0 && g_pl.alive && g_en[self].kind != EK_SEEKER) test(g_pl.x, g_pl.z, PLAYER_R);
        if (!hit) break;
        float d = sqrtf(bx * bx + bz * bz);
        float b = atan2f(bx, bz);
        float off = br >= d ? PI_F * 0.5f : asinf(br / d);
        float lat = bx * dz - bz * dx; // > 0: obstacle to the right of the path -> pass on its left
        des = lat > 0 ? b - off - 0.06f : b + off + 0.06f;
    }
    return wrap_pi(des);
}

bool lead_aim(float sx, float sz, float tx, float tz, float tvx, float tvz, float speed, float *ax, float *az) {
    float dx = tx - sx, dz = tz - sz;
    float a = tvx * tvx + tvz * tvz - speed * speed;
    float b = 2 * (dx * tvx + dz * tvz);
    float c = dx * dx + dz * dz;
    float t;
    if (fabsf(a) < 1e-3f) {
        if (fabsf(b) < 1e-6f) return false;
        t = -c / b;
    } else {
        float disc = b * b - 4 * a * c;
        if (disc < 0) return false;
        float sq = sqrtf(disc);
        float t1 = (-b - sq) / (2 * a), t2 = (-b + sq) / (2 * a);
        t = (t1 > 0 && (t1 < t2 || t2 <= 0)) ? t1 : t2;
    }
    if (t <= 0 || t > 4) return false;
    *ax = tx + tvx * t;
    *az = tz + tvz * t;
    return true;
}

bool move_body(float *x, float *z, float *yaw, float *spd, float thr, float turn,
               float maxF, float maxR, float turnRate, float r, float dt, int self) {
    float target = thr >= 0 ? thr * maxF : thr * maxR;
    float acc = 20.0f * dt;
    if (*spd < target) *spd = fminf(*spd + acc, target);
    else *spd = fmaxf(*spd - acc, target);
    *yaw = wrap_pi(*yaw + clampf(turn, -1, 1) * turnRate * dt);
    float nx = *x + sinf(*yaw) * *spd * dt, nz = *z + cosf(*yaw) * *spd * dt;
    bool blocked = false;
    for (int i = 0; i < g_nobst; i++) {
        const Obst &o = g_obst[i];
        float dx = nx - o.x, dz = nz - o.z, mind = o.r + r;
        float d2 = dx * dx + dz * dz;
        if (d2 < mind * mind) {
            float d = sqrtf(d2) + 1e-4f;
            nx = o.x + dx / d * mind;
            nz = o.z + dz / d * mind;
            blocked = true;
        }
    }
    for (int i = -1; i < MAX_EN; i++) {
        float ox, oz, orr;
        if (i == self) continue;
        if (i < 0) {
            if (!g_pl.alive) continue;
            ox = g_pl.x; oz = g_pl.z; orr = PLAYER_R;
        } else {
            const Enemy &e = g_en[i];
            if (!e.alive || e.kind == EK_SEEKER || e.state == AS_SPAWN) continue;
            ox = e.x; oz = e.z; orr = g_kind[e.kind].r;
        }
        float dx = nx - ox, dz = nz - oz, mind = orr + r;
        float d2 = dx * dx + dz * dz;
        if (d2 < mind * mind) {
            float d = sqrtf(d2) + 1e-4f;
            nx = ox + dx / d * mind;
            nz = oz + dz / d * mind;
            blocked = true;
        }
    }
    float rr = sqrtf(nx * nx + nz * nz);
    if (rr > ARENA_R) { nx *= ARENA_R / rr; nz *= ARENA_R / rr; blocked = true; }
    *x = nx;
    *z = nz;
    return blocked;
}

static int s_shell_id;

int fire_shell(float x, float z, float y, float yaw, int owner, float speed) {
    for (int i = 0; i < MAX_SHELL; i++) {
        Shell &s = g_shell[i];
        if (s.live) continue;
        s.live = true;
        s.owner = owner;
        s.id = ++s_shell_id;
        s.x = x + sinf(yaw) * 4.2f;
        s.z = z + cosf(yaw) * 4.2f;
        s.y = y;
        s.vx = sinf(yaw) * speed;
        s.vz = cosf(yaw) * speed;
        s.life = SHELL_RANGE / speed;
        return i;
    }
    return -1;
}

void ai_set_state(Enemy &e, int s) {
    if (e.state != s) g_ai_stats[s]++;
    e.prevState = e.state;
    e.state = s;
    e.stateT = 0;
}

static void hull_half(int kind, float *hw, float *hl) {
    *hw = kind == EK_HAMMER ? 2.2f : 1.9f;
    *hl = kind == EK_HAMMER ? 3.4f : 3.6f;
}

// Simulates e holding (thr, turn) for up to 1.6 s against shell s (same motion model as
// move_body) and returns the smallest clearance between the shell and the hull box
// (negative = hit); *tc = when it is smallest.
static float dodge_margin(const Enemy &e, const Shell &s, float thr, float turn, float *tc) {
    const KindInfo &k = g_kind[e.kind];
    float hw, hl;
    hull_half(e.kind, &hw, &hl);
    float x = e.x, z = e.z, yaw = e.yaw, spd = e.spd;
    float vt = thr >= 0 ? thr * k.maxF : thr * k.maxR;
    const float h = 0.04f;
    float best = 1e9f;
    *tc = 0;
    float v2 = s.vx * s.vx + s.vz * s.vz;
    float tpass = ((e.x - s.x) * s.vx + (e.z - s.z) * s.vz) / v2 + 0.3f; // shell is past by then
    float tmax = fminf(1.6f, tpass);
    for (float t = 0; t <= tmax; t += h) {
        float dx = s.x + s.vx * t - x, dz = s.z + s.vz * t - z;
        float c = cosf(yaw), sn = sinf(yaw);
        float m = fmaxf(fabsf(dx * c - dz * sn) - hw, fabsf(dx * sn + dz * c) - hl);
        if (m < best) { best = m; *tc = t; }
        float a = 20.0f * h;
        spd = spd < vt ? fminf(spd + a, vt) : fmaxf(spd - a, vt);
        yaw += turn * k.turn * h;
        x += sinf(yaw) * spd * h;
        z += cosf(yaw) * spd * h;
    }
    return best;
}

// A player shell that will hit e within 1.6 s if e carries on as it is. The shell was
// probably aimed with lead, at where e is going, so the dodge is planned: each of the nine
// throttle x turn choices is simulated against the shell's path and the one that clears the
// hull by the most is kept. Returns the shell id or -1; fills evadeThr/evadeTurn/evadeDur
// only for a shell not seen before (the caller rolls the dice once per shell).
static int incoming_threat(Enemy &e) {
    const KindInfo &k = g_kind[e.kind];
    float cur = e.spd >= 0 ? e.spd / k.maxF : e.spd / k.maxR; // as a throttle value
    for (int i = 0; i < MAX_SHELL; i++) {
        const Shell &s = g_shell[i];
        if (!s.live || s.owner != -1) continue;
        float rx = e.x - s.x, rz = e.z - s.z;
        if (rx * s.vx + rz * s.vz < 0) continue;                  // already past
        if (fabsf(rx * s.vz - rz * s.vx) > 20.0f * PLAYER_SHELL_SPEED) continue; // far off line
        if (s.id == e.lastShell) return s.id;
        float tc;
        if (dodge_margin(e, s, cur, 0, &tc) > 0.8f) continue;
        float bestM = -1e9f;
        for (int a = -1; a <= 1; a++)
            for (int b = -1; b <= 1; b++) {
                float t2, m = dodge_margin(e, s, (float)a, (float)b, &t2);
                if (m > bestM) { bestM = m; e.evadeThr = (float)a; e.evadeTurn = (float)b; e.evadeDur = t2 + 0.2f; }
            }
#ifdef IH_DEBUG_DODGE
        float tn, mn = dodge_margin(e, s, cur, 0, &tn);
        e32_log("dodge kind=%d spd=%.1f margin_now=%.1f best=%.1f thr=%.0f turn=%.0f tc=%.2f", e.kind, e.spd, mn, bestM,
                e.evadeThr, e.evadeTurn, tn);
#endif
        return s.id;
    }
    return -1;
}

static bool find_cover(const Enemy &e, float *cx, float *cz) {
    float best = 1e9f;
    for (int i = 0; i < g_nobst; i++) {
        const Obst &o = g_obst[i];
        if (o.kind == OB_PYLON || o.h < 3.0f || o.r < 2.5f) continue;
        float d = dist2d(e.x, e.z, o.x, o.z);
        if (d > 75) continue;
        float px = o.x - g_pl.x, pz = o.z - g_pl.z, pd = sqrtf(px * px + pz * pz);
        if (pd < 30) continue;
        float hx = o.x + px / pd * (o.r + 5.0f), hz = o.z + pz / pd * (o.r + 5.0f);
        if (hx * hx + hz * hz > (ARENA_R - 12) * (ARENA_R - 12)) continue;
        if (point_blocked(hx, hz, 3.4f)) continue;
        if (los_clear(hx, hz, g_pl.x, g_pl.z, 1.5f)) continue;
        float cost = dist2d(e.x, e.z, hx, hz);
        if (cost < best) { best = cost; *cx = hx; *cz = hz; }
    }
    return best < 1e9f;
}

static bool friendly_in_line(int self, float yaw, float range) {
    const Enemy &me = g_en[self];
    float dx = sinf(yaw), dz = cosf(yaw);
    for (int i = 0; i < MAX_EN; i++) {
        const Enemy &o = g_en[i];
        if (!o.alive || i == self || o.state == AS_SPAWN) continue;
        float rx = o.x - me.x, rz = o.z - me.z;
        float proj = rx * dx + rz * dz;
        if (proj < 0 || proj > range) continue;
        if (fabsf(rx * dz - rz * dx) < g_kind[o.kind].r + 1.5f) return true;
    }
    return false;
}

void ai_director(float dt) {
    static float t;
    t -= dt;
    if (t > 0) return;
    t = 1.2f;
    int idx[MAX_EN], n = 0;
    for (int i = 0; i < MAX_EN; i++)
        if (g_en[i].alive && g_en[i].kind != EK_SEEKER && g_en[i].state != AS_SPAWN) idx[n++] = i;
    for (int a = 1; a < n; a++) // sort by distance to the player (insertion sort, n <= 6)
        for (int b = a; b > 0; b--) {
            float da = dist2d(g_en[idx[b]].x, g_en[idx[b]].z, g_pl.x, g_pl.z);
            float db = dist2d(g_en[idx[b - 1]].x, g_en[idx[b - 1]].z, g_pl.x, g_pl.z);
            if (da < db) { int tmp = idx[b]; idx[b] = idx[b - 1]; idx[b - 1] = tmp; }
        }
    static const float kFlank[] = {1.9f, -1.9f, PI_F, 1.2f, -1.2f};
    for (int r = 0; r < n; r++) {
        Enemy &e = g_en[idx[r]];
        int role = (r == 0 || !g_skill.flank) ? ROLE_ANCHOR : ROLE_FLANK;
        if (role == ROLE_FLANK && e.role != ROLE_FLANK) {
            // take the flank on the side it is already on, so flankers don't cross the player's sights
            float rel = wrap_pi(bearing(g_pl.x, g_pl.z, e.x, e.z) - g_pl.yaw);
            float a = kFlank[(r - 1) % 5];
            e.flankAng = (rel >= 0) ? fabsf(a) : -fabsf(a);
            e.flankDone = false;
        }
        e.role = role;
    }
    // pincer: who is the player aiming at?
    g_pinch = -1;
    for (int i = 0; i < MAX_EN; i++)
        if (g_en[i].alive && g_en[i].aimedT > 0.2f) g_pinch = i;
}

static void seeker_update(Enemy &e, int idx, float dt, float dist, float brg) {
    const KindInfo &k = g_kind[EK_SEEKER];
    e.age += dt;
    float amp = (e.aimedT > 0 ? 0.95f : 0.5f);
    float des = brg + sinf(e.age * 3.1f + idx * 1.7f) * amp;
    if (dist < 28) des = brg; // terminal dive
    else des = steer_avoid(e.x, e.z, des, fminf(dist, 22.0f), k.r, idx);
    float err = wrap_pi(des - e.yaw);
    float px = e.x, pz = e.z;
    move_body(&e.x, &e.z, &e.yaw, &e.spd, 1.0f, err * 3.0f, k.maxF, 0, k.turn, k.r, dt, idx);
    e.vx = (e.x - px) / dt;
    e.vz = (e.z - pz) / dt;
    e.y = 2.0f + 0.7f * sinf(e.age * 4.0f);
    e.tyaw = e.yaw;
    if (dist < 5.6f && g_pl.alive) game_seeker_blast(idx);
    else if (e.age > 30) game_seeker_blast(idx); // fuel out
}

static void enemy_update(Enemy &e, int idx, float dt) {
    const KindInfo &k = g_kind[e.kind];
    float dist = dist2d(e.x, e.z, g_pl.x, g_pl.z);
    float brg = bearing(e.x, e.z, g_pl.x, g_pl.z);
    e.stateT += dt;
    e.recoil = fmaxf(0.0f, e.recoil - dt * 2.5f);
    e.blip = fmaxf(0.0f, e.blip - dt * 0.55f);

    // is the player looking down our throat?
    bool aimed = false;
    if (g_pl.alive && dist < 230) {
        float from = bearing(g_pl.x, g_pl.z, e.x, e.z);
        aimed = fabsf(wrap_pi(from - g_pl.yaw)) < atanf(4.5f / fmaxf(dist, 1.0f)) + 0.03f;
    }
    if (e.kind == EK_SEEKER) {
        e.aimedT = aimed ? e.aimedT + dt : 0;
        seeker_update(e, idx, dt, dist, brg);
        return;
    }
    if (e.state == AS_SPAWN) {
        if (e.stateT > 1.3f) ai_set_state(e, AS_ENGAGE);
        e.tyaw = e.yaw;
        return;
    }
    e.los = g_pl.alive && los_clear(e.x, e.z, g_pl.x, g_pl.z, 1.6f);
    aimed = aimed && e.los;
    e.aimedT = aimed ? e.aimedT + dt : 0;

    // ---- reactions ----
    bool shellDodge = e.state == AS_EVADE && e.evadeYaw > 50;
    if (!shellDodge && e.state != AS_UNSTICK) {
        int sid = incoming_threat(e);
        if (sid >= 0 && sid != e.lastShell) {
            e.lastShell = sid; // roll once per shell
            float chance = g_skill.evadeChance * (e.kind == EK_STINGER ? 1.3f : 0.8f);
            if (frand() < chance) { e.evadeYaw = 99; ai_set_state(e, AS_EVADE); }
        } else if (e.aimedT > g_skill.react && e.state != AS_COVER && e.reload > 0.8f) {
            e.aimedT = -2.0f; // don't re-trigger at once
            float cx, cz;
            if (frand() < g_skill.coverChance && find_cover(e, &cx, &cz)) {
                e.coverX = cx; e.coverZ = cz;
                ai_set_state(e, AS_COVER);
            } else {
                // break out of the sights sideways, changing speed at random so a lead shot misses
                float side = (frand() < 0.5f) ? 1.0f : -1.0f;
                e.evadeYaw = bearing(g_pl.x, g_pl.z, e.x, e.z) + side * PI_F * 0.5f;
                e.evadeDur = e.kind == EK_STINGER ? 1.4f : 2.0f;
                e.evadeThr = 1;
                e.jukeT = 0.2f + frand() * 0.3f;
                ai_set_state(e, AS_EVADE);
            }
        }
    }

    // ---- movement ----
    float des = brg, thr = 0, look = 26.0f;
    bool faceReverse = false;
    switch (e.state) {
    case AS_ENGAGE: {
        if (e.role == ROLE_FLANK && !e.flankDone) { ai_set_state(e, AS_FLANK); break; }
        float pref = k.pref;
        if (g_skill.flank && g_pinch >= 0 && g_pinch != idx) pref *= 0.65f; // the player is busy with someone else: press in
        e.orbitT -= dt;
        if (e.orbitT <= 0) { e.orbit = frand() < 0.5f ? -1.0f : 1.0f; e.orbitT = 2.5f + frand() * 3.5f; }
        if (!e.los) { des = brg; thr = 1; look = fminf(30.0f, dist); }
        else if (dist > pref + 25) { des = brg + e.orbit * 0.45f; thr = 1; }              // zig-zag in
        else if (dist < pref - 25) { des = brg + e.orbit * 0.35f; thr = -0.9f; faceReverse = true; }
        else { des = brg + e.orbit * (PI_F * 0.5f - 0.3f); thr = e.kind == EK_STINGER ? 1.0f : 0.7f; }
        break;
    }
    case AS_FLANK: {
        float tx = g_pl.x + sinf(g_pl.yaw + e.flankAng) * 75.0f;
        float tz = g_pl.z + cosf(g_pl.yaw + e.flankAng) * 75.0f;
        float rr = sqrtf(tx * tx + tz * tz);
        if (rr > ARENA_R - 20) { tx *= (ARENA_R - 20) / rr; tz *= (ARENA_R - 20) / rr; }
        float dt2 = dist2d(e.x, e.z, tx, tz);
        if (dt2 < 18 || e.stateT > 14 || dist < 32) { e.flankDone = true; ai_set_state(e, AS_ENGAGE); }
        des = bearing(e.x, e.z, tx, tz);
        thr = 1;
        look = fminf(30.0f, dt2);
        break;
    }
    case AS_EVADE:
        if (e.evadeYaw > 50) { des = e.yaw; thr = e.evadeThr; faceReverse = true; } // shell dodge (planned)
        else {                                                                       // break away sideways
            des = e.evadeYaw;
            e.jukeT -= dt;
            if (e.jukeT <= 0) {
                static const float kJuke[3] = {1.0f, 0.15f, -0.8f};
                e.evadeThr = kJuke[e32_random() % 3];
                e.jukeT = 0.3f + frand() * 0.35f;
            }
            thr = e.evadeThr;
            faceReverse = thr < 0;
        }
        if (e.stateT > e.evadeDur) ai_set_state(e, AS_ENGAGE);
        break;
    case AS_COVER: {
        float dc = dist2d(e.x, e.z, e.coverX, e.coverZ);
        if (dc > 3.5f) { des = bearing(e.x, e.z, e.coverX, e.coverZ); thr = dc > 12 ? 1.0f : 0.5f; look = fminf(26.0f, dc); }
        else { des = brg; thr = 0; } // hull toward the player, ready to come out
        if ((e.reload <= 0 && e.stateT > 1.5f) || e.stateT > 9) ai_set_state(e, AS_ENGAGE);
        break;
    }
    case AS_UNSTICK:
        des = e.yaw + e.orbit;
        thr = -1;
        if (e.stateT > 0.9f) ai_set_state(e, e.prevState == AS_UNSTICK ? AS_ENGAGE : e.prevState);
        break;
    }
    if (e.state != AS_UNSTICK && thr > 0 && !(e.state == AS_EVADE && e.evadeYaw > 50)) des = steer_avoid(e.x, e.z, des, look, k.r, idx);
    float err = wrap_pi(des - e.yaw);
    float turn = clampf(err * 2.5f, -1, 1);
    if (e.state == AS_UNSTICK) turn = e.orbit;
    if (shellDodge || (e.state == AS_EVADE && e.evadeYaw > 50)) turn = e.evadeTurn;
    if (!faceReverse && thr > 0) thr *= fabsf(err) > 1.2f ? 0.15f : (fabsf(err) > 0.6f ? 0.55f : 1.0f);
    float px = e.x, pz = e.z;
    move_body(&e.x, &e.z, &e.yaw, &e.spd, thr, turn, k.maxF, k.maxR, k.turn, k.r, dt, idx);
    e.vx = (e.x - px) / dt;
    e.vz = (e.z - pz) / dt;
    float moved = dist2d(px, pz, e.x, e.z);
    if (fabsf(thr) > 0.4f && moved < fabsf(thr) * k.maxF * dt * 0.2f) e.stuckT += dt;
    else e.stuckT = fmaxf(0.0f, e.stuckT - dt);
    if (e.stuckT > 1.2f && e.state != AS_UNSTICK) {
        e.stuckT = 0;
        e.orbit = frand() < 0.5f ? -1.0f : 1.0f;
        ai_set_state(e, AS_UNSTICK);
    }

    // ---- gunnery ----
    float ax = g_pl.x, az = g_pl.z;
#ifndef IH_DUMB_AI
    lead_aim(e.x, e.z, g_pl.x, g_pl.z, g_pl.vx, g_pl.vz, ENEMY_SHELL_SPEED, &ax, &az);
#endif
    float aimYaw = bearing(e.x, e.z, ax, az) + e.aimOff;
    float terr = wrap_pi(aimYaw - e.tyaw);
    float tstep = g_skill.turretRate * k.turretK * dt;
    e.tyaw = wrap_pi(e.tyaw + clampf(terr, -tstep, tstep));
    e.reload -= dt;
    bool hidden = e.state == AS_COVER && dist2d(e.x, e.z, e.coverX, e.coverZ) <= 3.5f;
    if (g_pl.alive && !hidden && e.reload <= 0 && e.los && dist < 235 && fabsf(terr) < 0.035f &&
        !friendly_in_line(idx, e.tyaw, dist)) {
        fire_shell(e.x, e.z, 1.65f, e.tyaw, idx, ENEMY_SHELL_SPEED);
        e.recoil = 1.0f;
        e.reload = k.reload * g_skill.reloadK * (0.85f + 0.3f * frand());
        e.aimOff = frand2() * g_skill.aimErr;
        game_enemy_fired(idx);
        // shoot and scoot
        float cx, cz;
        if (e.kind == EK_HAMMER && e.state == AS_ENGAGE && frand() < g_skill.coverChance * 0.7f && find_cover(e, &cx, &cz)) {
            e.coverX = cx; e.coverZ = cz;
            ai_set_state(e, AS_COVER);
        }
    }
}

void ai_update(float dt) {
    ai_director(dt);
    for (int i = 0; i < MAX_EN; i++)
        if (g_en[i].alive) enemy_update(g_en[i], i, dt);
}

// The player's autopilot: drives the title-screen demo (and IH_AUTOPLAY test builds).
void autopilot(float dt, float *thr, float *turn, bool *fire) {
    static float wander;
    wander += dt * 0.3f;
    int best = -1;
    float bestScore = 1e9f;
    for (int i = 0; i < MAX_EN; i++) {
        const Enemy &e = g_en[i];
        if (!e.alive || e.state == AS_SPAWN) continue;
        float d = dist2d(g_pl.x, g_pl.z, e.x, e.z);
        bool los = los_clear(g_pl.x, g_pl.z, e.x, e.z, 1.5f);
        float s = d + (los ? 0 : 120) - (e.kind == EK_SEEKER ? 80 : 0);
        if (s < bestScore) { bestScore = s; best = i; }
    }
    *fire = false;
    float des;
    if (best < 0) {
        float rc = sqrtf(g_pl.x * g_pl.x + g_pl.z * g_pl.z);
        des = rc > 150 ? bearing(g_pl.x, g_pl.z, 0, 0) : g_pl.yaw + sinf(wander) * 0.6f;
        des = steer_avoid(g_pl.x, g_pl.z, des, 25, PLAYER_R, -1);
        *thr = 0.6f;
    } else {
        const Enemy &e = g_en[best];
        float d = dist2d(g_pl.x, g_pl.z, e.x, e.z);
        float ax = e.x, az = e.z;
        lead_aim(g_pl.x, g_pl.z, e.x, e.z, e.vx, e.vz, PLAYER_SHELL_SPEED, &ax, &az);
        bool los = los_clear(g_pl.x, g_pl.z, e.x, e.z, 1.5f);
        if (los) {
            des = bearing(g_pl.x, g_pl.z, ax, az);
            float err = wrap_pi(des - g_pl.yaw);
            *fire = fabsf(err) < atanf(2.0f / fmaxf(d, 1.0f)) && d < SHELL_RANGE - 10;
            if (e.kind == EK_SEEKER) *thr = -0.5f;
            else *thr = d > 120 ? 0.8f : (d < 40 ? -0.6f : 0.25f);
        } else {
            des = steer_avoid(g_pl.x, g_pl.z, bearing(g_pl.x, g_pl.z, e.x, e.z), fminf(30.0f, d), PLAYER_R, -1);
            *thr = 1.0f;
        }
    }
    float err = wrap_pi(des - g_pl.yaw);
    *turn = clampf(err * 3.0f, -1, 1);
    if (*thr > 0 && fabsf(err) > 1.0f) *thr *= 0.3f;
}
