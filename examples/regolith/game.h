// game.h - shared state for REGOLITH RESCUE.
#pragma once
#include "gfx.h"

#define PI_F 3.14159265f

// ---- terrain: a TN x TN heightmap, TC metres per cell, split into 8x8-cell chunks ----
#if GFX_LITE // ESP32: a coarser grid over the same 504 m world
#define TN 64
#define TC 8.0f
#else
#define TN 128
#define TC 4.0f
#endif
#define TSIZE ((TN - 1) * TC)
#define TCHUNK 8
#define TNCH ((TN - 1 + TCHUNK - 1) / TCHUNK)
#define MM 72 // minimap size in pixels

#define MAX_PAD 8
#define MAX_VENT 8
#define CABIN 4

// ---- lander ----
#define THRUST 9.5f        // m/s^2 at full throttle, empty cabin
#define FUEL_RATE 1.9f     // fuel units per second at full throttle (of 100)
#define MAX_TILT 0.65f     // radians
#define SAFE_VY 4.5f       // fastest survivable vertical touchdown, m/s
#define SAFE_HS 3.5f       // fastest survivable sideways touchdown
#define MAX_LAND_TILT 0.45f
#define MAX_SLOPE 0.42f
#define LEG_H 1.5f         // ship origin height above the ground when standing level

struct MoonDef {
    const char *name;
    float grav;
    int pads;              // crew pads
    float meteorGap;       // seconds between meteors (average)
    int vents;             // ice geysers
    bool lava;             // basins flooded with lava
    float relief;          // hill height
    int craters;
    float mesa;            // chance a crew pad sits on a raised mesa
    uint16_t face, edge, fog, sky, beam;
    uint16_t planetA, planetB;
    bool rings;
};
extern const MoonDef g_moons[3];
extern MoonDef g_md;   // the current moon (scaled for the difficulty cycle)
extern int g_level;    // 0-based

enum { PAD_BASE, PAD_CREW };
struct Pad {
    float x, z, y, r;
    int type;
    int crew;          // still waiting here
    float o2;          // seconds of oxygen left (crew pads)
    bool lost;         // ran out of oxygen
    float domeX, domeZ, domeYaw;
};
extern Pad g_pad[MAX_PAD];
extern int g_npad;

enum { VENT_IDLE, VENT_WARN, VENT_ERUPT };
struct Vent { float x, z, y; int state; float t, period; };
extern Vent g_vent[MAX_VENT];
extern int g_nvent;

extern float g_lava_level;
extern V3 g_sun;
#if !GFX_LITE
extern uint16_t g_minimap[MM * MM];
#endif

void  world_generate(int level, uint32_t seed);
float terrain_h(float x, float z);
V3    terrain_normal(float x, float z);
bool  terrain_is_lava(float x, float z);
void  terrain_crater(float x, float z, float r, float depth);
void  terrain_draw(void);
void  terrain_colors_dirty(void);
void  minimap_build(void);

// ---- the lander ----
struct Ship {
    bool alive, landed;
    V3 p, v;
    float yaw, pitch, roll, thr;
    float fuel, hull;
    int crew;
    int crewFrom[CABIN];
    int pad;           // pad landed on, -1 if none
    float landT, deadT, hitT, alt;
    bool assist;
};
extern Ship g_ship;

struct Input {
    float pitch, roll;  // target attitude, radians
    float thr;          // 0..1
    float yaw;          // rad/s
};

// meteors (main.cpp)
#define MAX_METEOR 8
struct Meteor { bool live; V3 p, v; float tx, tz, ty, t, r; float spin; };
extern Meteor g_met[MAX_METEOR];

extern float g_time;
extern bool g_demo;
extern int g_walkers_to_ship;

float wrap_pi(float a);
float frand(void);
float frand2(void);
static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline float approach(float v, float t, float d) { return v < t ? fminf(v + d, t) : fmaxf(v - d, t); }
static inline float dist2d(float ax, float az, float bx, float bz) { float dx = bx - ax, dz = bz - az; return sqrtf(dx * dx + dz * dz); }

// attitude that points the thrust along (ax, ay, az) for a ship facing yaw; returns the tilt
float tilt_for_accel(float ax, float ay, float az, float yaw, float maxTilt, float *pitch, float *roll);
float ship_mass(void);
int   pad_base(void);

// pilot.cpp
void autopilot(float dt, Input *in);
extern int g_pilot_force;
int  pilot_target(void);
