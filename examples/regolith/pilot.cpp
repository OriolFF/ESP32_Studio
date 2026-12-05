// pilot.cpp - the autopilot that flies the attract demo and the automated tests.
//
// It plans like a player would: pick the crew pad with the best mix of distance and oxygen
// urgency (or head home when the cabin is full or fuel runs low), climb to a cruise height
// that clears the highest ground along the route, brake on a sqrt(2*a*d) profile so it
// arrives stopped over the pad, then descend at a sink rate that shrinks with height.
// Meteor warning rings and erupting geysers push its desired velocity away from them.
// The control law turns a desired acceleration into thrust direction (tilt) + throttle.
#include "game.h"

static int s_target = -1;
int g_pilot_force = -1; // guided mode: the pad the pilot chose (-1 = the planner decides)
static float s_retarget;

float tilt_for_accel(float ax, float ay, float az, float yaw, float maxTilt, float *pitch, float *roll) {
    float fx = sinf(yaw), fz = cosf(yaw);      // forward
    float rx = cosf(yaw), rz = -sinf(yaw);     // right
    float lz = ax * fx + az * fz, lx = ax * rx + az * rz;
    float ly = fmaxf(ay, 0.05f);
    float hl = sqrtf(lx * lx + lz * lz);
    float tilt = atan2f(hl, ly);
    if (tilt > maxTilt) { // keep the direction, cap the lean
        float s = tanf(maxTilt) * ly / fmaxf(hl, 1e-6f);
        lx *= s; lz *= s;
        tilt = maxTilt;
    }
    float len = sqrtf(lx * lx + ly * ly + lz * lz);
    *roll = asinf(clampf(-lx / len, -1, 1));
    *pitch = atan2f(lz, ly);
    return tilt;
}

// fuel for a hop of d metres: climb, cruise (~9 m/s average) and land, burning at roughly
// hover throttle, which grows with gravity and with every passenger aboard
static float fuel_to_reach(float d, float mass) {
    float hover = g_md.grav * mass / THRUST;
    return (d / 9.0f + 22.0f) * hover * FUEL_RATE * mass * 1.15f;
}

static bool pad_feasible(int i, float slack) {
    const Ship &s = g_ship;
    const Pad &p = g_pad[i];
    if (p.type != PAD_CREW || p.crew <= 0 || p.lost) return false;
    if (s.crew + g_walkers_to_ship >= CABIN) return false;
    int base = pad_base();
    float d = dist2d(s.p.x, s.p.z, p.x, p.z);
    if (p.o2 < d / 12.0f + 10.0f) return false;
    float back = dist2d(p.x, p.z, g_pad[base].x, g_pad[base].z);
    return s.fuel * slack >= fuel_to_reach(d, ship_mass()) + fuel_to_reach(back, ship_mass() + 0.12f * p.crew) + 5;
}

int pilot_target(void) {
    const Ship &s = g_ship;
    int base = pad_base();
    float dBase = dist2d(s.p.x, s.p.z, g_pad[base].x, g_pad[base].z);
    if (s.crew + g_walkers_to_ship >= CABIN) return base;
    int best = -1;
    float bestCost = 1e9f;
    for (int i = 0; i < g_npad; i++) {
        const Pad &p = g_pad[i];
        if (p.type != PAD_CREW || p.crew <= 0 || p.lost) continue;
        float d = dist2d(s.p.x, s.p.z, p.x, p.z);
        float eta = d / 12.0f + 10.0f;
        if (p.o2 < eta) continue; // cannot make it in time
        float back = dist2d(p.x, p.z, g_pad[base].x, g_pad[base].z);
        if (s.fuel < fuel_to_reach(d, ship_mass()) + fuel_to_reach(back, ship_mass() + 0.12f * p.crew) + 5) continue;
        float cost = d + p.o2 * 0.6f - p.crew * 10.0f;
        if (cost < bestCost) { bestCost = cost; best = i; }
    }
    if (best < 0) return base;
    if (s.crew > 0 && s.fuel < fuel_to_reach(dBase, ship_mass()) + 8) return base;
    return best;
}

void autopilot(float dt, Input *in) {
    Ship &s = g_ship;
    in->yaw = 0;
    in->pitch = 0;
    in->roll = 0;
    in->thr = 0;
    if (!s.alive) return;
    float mass = ship_mass();
    float g = g_md.grav;

    if (s.landed) {
        s_retarget = 0;
        if (s.pad >= 0) {
            const Pad &p = g_pad[s.pad];
            bool wait = false;
            if (s.landT < 1.0f) wait = true;
            if (g_walkers_to_ship > 0) wait = true;
            if (p.type == PAD_CREW && p.crew > 0 && !p.lost && s.crew + g_walkers_to_ship < CABIN) wait = true;
            if (p.type == PAD_BASE && (s.crew > 0 || s.fuel < 97 || s.hull < 60)) wait = true;
            if (p.type == PAD_BASE) {
                bool anyCrew = false;
                for (int i = 0; i < g_npad; i++) if (g_pad[i].type == PAD_CREW && g_pad[i].crew > 0 && !g_pad[i].lost) anyCrew = true;
                if (!anyCrew && s.crew == 0) wait = true; // nothing left to do
            }
            if (wait) return;
        }
        s_target = pilot_target();
        if (s.pad == s_target) return;
        in->thr = 1; // lift off
        return;
    }

    s_retarget -= dt;
    if (s_target < 0 || s_retarget <= 0) {
        // stay committed to a crew pad once on the way (re-planning every second would
        // otherwise charge the climb and landing overhead again and turn back halfway)
        bool keep = s_target >= 0 && g_pad[s_target].type == PAD_CREW && pad_feasible(s_target, 1.35f);
        if (!keep) s_target = pilot_target();
        s_retarget = 1.0f;
    }
    if (g_pilot_force >= 0) s_target = g_pilot_force;
    const Pad &tp = g_pad[s_target];
    float dx = tp.x - s.p.x, dz = tp.z - s.p.z;
    float dist = sqrtf(dx * dx + dz * dz);
    float ux = dist > 0.01f ? dx / dist : 0, uz = dist > 0.01f ? dz / dist : 0;
    float hs = sqrtf(s.v.x * s.v.x + s.v.z * s.v.z);

    // horizontal speed profile: cruise, then brake to arrive stopped
    // the hardest it can brake without losing height: gravity * tan(max lean), with margin
    float brake = 0.6f * g * tanf(MAX_TILT) / mass;
    float sp = fminf(15.0f, sqrtf(2 * brake * fmaxf(0.0f, dist - 0.3f)));
    sp = fminf(sp, dist * 0.9f);
    float vdx = ux * sp, vdz = uz * sp;

    // hazards
    for (int i = 0; i < MAX_METEOR; i++) {
        const Meteor &m = g_met[i];
        if (!m.live) continue;
        float d = dist2d(s.p.x, s.p.z, m.tx, m.tz);
        float danger = m.r * 3.0f + 10.0f;
        if (d < danger && m.t < 3.0f) {
            float ax = s.p.x - m.tx, az = s.p.z - m.tz;
            float l = fmaxf(0.5f, sqrtf(ax * ax + az * az));
            float k = 14.0f * (1 - d / danger) + 4.0f;
            vdx += ax / l * k;
            vdz += az / l * k;
        }
    }
    for (int i = 0; i < g_nvent; i++) {
        const Vent &v = g_vent[i];
        if (v.state == VENT_IDLE) continue;
        float d = dist2d(s.p.x, s.p.z, v.x, v.z);
        if (d < 16) {
            float ax = s.p.x - v.x, az = s.p.z - v.z, l = fmaxf(0.5f, sqrtf(ax * ax + az * az));
            vdx += ax / l * 8;
            vdz += az / l * 8;
        }
    }

    // vertical: clear the highest ground ahead, then a careful descent over the pad
    float ground = terrain_h(s.p.x, s.p.z);
    float alt = s.p.y - LEG_H - ground;
    float maxh = ground;
    for (int k = 1; k <= 14; k++) {
        float d = fminf(dist, k * 9.0f);
        float h = terrain_h(s.p.x + ux * d, s.p.z + uz * d);
        if (h > maxh) maxh = h;
        // and a little to each side of the track
        float hs1 = terrain_h(s.p.x + ux * d + uz * 5, s.p.z + uz * d - ux * 5);
        float hs2 = terrain_h(s.p.x + ux * d - uz * 5, s.p.z + uz * d + ux * 5);
        if (hs1 > maxh) maxh = hs1;
        if (hs2 > maxh) maxh = hs2;
    }
    // where the ship is going to be in a couple of seconds matters too
    float aheadH = terrain_h(s.p.x + s.v.x * 2.5f, s.p.z + s.v.z * 2.5f);
    if (aheadH > maxh) maxh = aheadH;
    float vyd;
    bool final = dist < 9.0f;
    if (!final) {
        float cruise = fmaxf(maxh, tp.y) + 20.0f;
        vyd = clampf((cruise - s.p.y) * 0.7f, -5.0f, 7.0f);
        if (alt < 7) vyd = fmaxf(vyd, 5.0f);
    } else {
        float hgt = s.p.y - LEG_H - tp.y;
        if (dist < 2.2f && hs < 1.2f) vyd = -clampf(hgt * 0.32f, 1.1f, 5.0f);
        else vyd = clampf((tp.y + LEG_H + 9 - s.p.y) * 0.6f, -2.5f, 4.0f);
        if (alt < 3 && (dist > 3.0f || hs > 1.5f)) vyd = fmaxf(vyd, 1.5f);
    }

    // control law: desired acceleration -> thrust direction and throttle
    float ax = (vdx - s.v.x) * 1.3f, az = (vdz - s.v.z) * 1.3f;
    float al = sqrtf(ax * ax + az * az);
    if (al > 5.0f) { ax *= 5.0f / al; az *= 5.0f / al; }
    float ay = (vyd - s.v.y) * 2.2f + g;
    ay = fmaxf(ay, 0.2f);
    float maxT = alt < 4 ? 0.18f : MAX_TILT;
    float pitch, roll;
    float tilt = tilt_for_accel(ax, ay, az, s.yaw, maxT, &pitch, &roll);
    in->pitch = pitch;
    in->roll = roll;
    in->thr = clampf(ay / cosf(tilt) / (THRUST / mass), 0, 1);

#ifdef RR_DEBUG_PILOT
    static float dbgT;
    dbgT += dt;
    if (dbgT > 2) {
        dbgT = 0;
        e32_log("pilot tgt=%d dist=%.0f p=(%.0f,%.0f,%.0f) v=(%.1f,%.1f,%.1f) alt=%.1f vyd=%.1f vd=(%.1f,%.1f) thr=%.2f tilt=%.2f fuel=%.0f",
                s_target, dist, s.p.x, s.p.y, s.p.z, s.v.x, s.v.y, s.v.z, alt, vyd, vdx, vdz, in->thr, tilt, s.fuel);
    }
#endif
    // face the direction of travel (nicer for the chase camera)
    if (dist > 12) {
        float want = atan2f(dx, dz);
        in->yaw = clampf(wrap_pi(want - s.yaw) * 1.5f, -1.2f, 1.2f);
    }
}
