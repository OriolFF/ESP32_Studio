// game.h - shared game state for IRON HORIZON.
#pragma once
#include "gfx.h"

#define PI_F 3.14159265f
#define ARENA_R 330.0f
#define MAX_OBST 96
#define MAX_EN 6
#define MAX_SHELL 32
#define PLAYER_R 3.0f
#define PLAYER_SHELL_SPEED 150.0f
#define ENEMY_SHELL_SPEED 95.0f
#define SHELL_RANGE 260.0f

enum { OB_PYRAMID, OB_BLOCK, OB_OBELISK, OB_PYLON };
struct Obst { float x, z, r, h, s, yaw; int kind; };

enum { EK_HAMMER, EK_STINGER, EK_SEEKER, EK_COUNT };
enum { AS_SPAWN, AS_ENGAGE, AS_FLANK, AS_EVADE, AS_COVER, AS_UNSTICK, AS_COUNT };
enum { ROLE_ANCHOR, ROLE_FLANK };

struct KindInfo {
    float maxF, maxR, turn;   // speeds (units/s) and hull turn rate (rad/s)
    float reload, pref;       // seconds between shots, preferred fighting range
    float r, h;               // collision radius and hit height
    int score;
    float turretK;            // turret turn rate multiplier
};
extern const KindInfo g_kind[EK_COUNT];

struct Enemy {
    bool alive;
    int kind;
    float x, z, y, yaw, tyaw, spd, vx, vz;
    float reload, recoil;
    int state, prevState;
    float stateT;
    int role;
    float flankAng;
    bool flankDone;
    float coverX, coverZ;
    float evadeYaw;           // EVADE without a shell: drive this way
    float evadeThr, evadeTurn, evadeDur; // EVADE: throttle (and turn, for a shell) to hold, and for how long
    float jukeT;              // EVADE without a shell: time to the next random speed change
    float aimOff, aimedT, stuckT, age;
    float orbit, orbitT;
    bool los;
    int lastShell;
    float blip, blipX, blipY; // radar
};

struct Shell { bool live; int owner; int id; float x, y, z, vx, vz, life; };

struct Player {
    bool alive;
    float x, z, yaw, spd, vx, vz;
    float reload, armor, hitT, recoil, shake, deadT, bumpT;
    int lives, score, nextLife;
};

struct Skill {
    float react;        // seconds before reacting to being aimed at
    float aimErr;       // radians of random aim error per shot
    float turretRate;   // rad/s
    float reloadK;      // reload time multiplier
    float evadeChance;  // chance to dodge a shell it sees coming
    float coverChance;  // chance to hide behind an obstacle while reloading
    bool flank;         // squad tactics on
};

extern Obst g_obst[MAX_OBST];
extern int g_nobst;
extern Enemy g_en[MAX_EN];
extern Shell g_shell[MAX_SHELL];
extern Player g_pl;
extern int g_wave;
extern float g_time;
extern Skill g_skill;
extern bool g_demo;
extern int g_ai_stats[AS_COUNT];
extern int g_pinch; // enemy the player is aiming at (others press in), or -1

float wrap_pi(float a);
float frand(void);  // [0,1)
float frand2(void); // [-1,1)
static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline float dist2d(float ax, float az, float bx, float bz) { float dx = bx - ax, dz = bz - az; return sqrtf(dx * dx + dz * dz); }
static inline float bearing(float ax, float az, float bx, float bz) { return atan2f(bx - ax, bz - az); }

float obst_r_at(const Obst &o, float y);
bool  enemy_hit_test(const Enemy &e, float x, float y, float z);
bool  los_clear(float x0, float z0, float x1, float z1, float y);
bool  point_blocked(float x, float z, float rad);
float steer_avoid(float x, float z, float des, float look, float selfR, int self);
bool  lead_aim(float sx, float sz, float tx, float tz, float tvx, float tvz, float speed, float *ax, float *az);
bool  move_body(float *x, float *z, float *yaw, float *spd, float thr, float turn,
                float maxF, float maxR, float turnRate, float r, float dt, int self);
int   fire_shell(float x, float z, float y, float yaw, int owner, float speed);

Skill skill_for_wave(int w);
void  ai_set_state(Enemy &e, int s);
void  ai_director(float dt);
void  ai_update(float dt);
void  autopilot(float dt, float *thr, float *turn, bool *fire);

// hooks implemented in main.cpp
void game_enemy_fired(int idx);
void game_seeker_blast(int idx);
