// gfx.h - a small software 3D renderer (shared design with IRON HORIZON), used by REGOLITH RESCUE.
//
// Everything is drawn into our own RGB565 framebuffer with a 1/z depth buffer, then sent to
// the screen as one e32_blit per frame. Faces are filled flat shaded triangles (z-buffered),
// edges are 3D lines depth-tested against those faces, which gives the vector look with real
// hidden-line removal. Needs ~900 KB of static RAM (fine on the UNO Q and in the browser).
#pragma once
#include <math.h>
#include <stdint.h>
#include "e32.h"

#define GFX_MAX_W 480
#define GFX_MAX_H 320
#define NEAR_Z 0.25f

struct V3 { float x, y, z; };
static inline V3 v3(float x, float y, float z) { V3 r = {x, y, z}; return r; }
static inline V3 operator+(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline V3 operator-(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline V3 operator*(V3 a, float k) { return v3(a.x * k, a.y * k, a.z * k); }
static inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 cross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline V3 vnorm(V3 a) { float l = sqrtf(dot(a, a)); return l > 1e-9f ? a * (1.0f / l) : a; }

// Row-major 3x3 rotation.
struct Mat3 { float m[9]; };
Mat3 mat_yaw(float yaw);                          // local +z -> (sin yaw, 0, cos yaw)
Mat3 mat_ypr(float yaw, float pitch, float roll);
static inline V3 mat_mul(const Mat3 &r, V3 v) {
    return v3(r.m[0] * v.x + r.m[1] * v.y + r.m[2] * v.z,
              r.m[3] * v.x + r.m[4] * v.y + r.m[5] * v.z,
              r.m[6] * v.x + r.m[7] * v.y + r.m[8] * v.z);
}

// ---- colours (RGB565) ----
static inline uint16_t rgb(int r, int g, int b) { return E32_RGB(r, g, b); }
static inline uint16_t shade(uint16_t c, int k) { // k: 0..256
    if (k >= 256) return c;
    if (k <= 0) return 0;
    uint32_t r = ((c >> 11) & 31) * k >> 8, g = ((c >> 5) & 63) * k >> 8, b = (c & 31) * k >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}
static inline uint16_t mixc(uint16_t a, uint16_t b, int t) { // t 0 -> a, 256 -> b
    if (t <= 0) return a;
    if (t >= 256) return b;
    int r = (((a >> 11) & 31) * (256 - t) + ((b >> 11) & 31) * t) >> 8;
    int g = (((a >> 5) & 63) * (256 - t) + ((b >> 5) & 63) * t) >> 8;
    int bl = ((a & 31) * (256 - t) + (b & 31) * t) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}
static inline int luma(uint16_t c) { return (((c >> 11) & 31) << 1) + ((c >> 5) & 63) + ((c & 31) << 1); }

struct Camera {
    float x, y, z, yaw, pitch;
    float f, cx, cy, horizon;
    float cyw, syw, cp, sp;
};
extern Camera g_cam;
extern int g_w, g_h;
extern uint16_t g_fb[GFX_MAX_W * GFX_MAX_H];
extern float g_zb[GFX_MAX_W * GFX_MAX_H];
extern float g_fog_start, g_fog_end;
extern uint16_t g_fog_col; // what distant things fade into
extern int g_render_mode; // 0 phosphor, 1 classic wireframe, 2 solid
extern int g_tris_drawn, g_lines_drawn;

void gfx_init(void);
void gfx_camera(float x, float y, float z, float yaw, float pitch, float fov_deg, float ox, float oy);
V3   gfx_to_cam(V3 w);
bool gfx_project(V3 c, float *sx, float *sy);
static inline bool gfx_world_to_screen(V3 w, float *sx, float *sy) { return gfx_project(gfx_to_cam(w), sx, sy); }
void gfx_clear_z(void);
int  gfx_fog_k(float dist); // 256 = clear, 0 = fully fogged

void gfx_poly(const V3 *cam_pts, int n, uint16_t col);                 // filled, z-buffered
// Shadow: darkens what is already drawn just under the polygon (no z write).
void gfx_poly_shadow(const V3 *cam_pts, int n, int k);
enum { L_Z = 1, L_FOG = 2, L_GLOW = 4 };
void gfx_line(V3 ca, V3 cb, uint16_t col, int flags);                  // camera space
static inline void gfx_line_w(V3 a, V3 b, uint16_t col, int flags) { gfx_line(gfx_to_cam(a), gfx_to_cam(b), col, flags); }
void gfx_dot(V3 c, uint16_t col, int size, int flags);                 // camera space
void gfx_line2d(int x0, int y0, int x1, int y1, uint16_t col);         // screen space, no z
void gfx_fill_circle2d(int cx, int cy, int r, uint16_t col);
void gfx_present(void);

// ---- meshes ----
#define MESH_MAX_V 40
#define MESH_MAX_F 40
#define MESH_MAX_E 96
struct Mesh {
    int nv, nf, ne;
    V3 v[MESH_MAX_V];
    uint8_t fn[MESH_MAX_F];
    uint8_t f[MESH_MAX_F][5];
    V3 n[MESH_MAX_F];
    uint8_t e[MESH_MAX_E][2];
    float radius;
};
void mesh_begin(Mesh *m);
int  mesh_v(Mesh *m, float x, float y, float z);
void mesh_f3(Mesh *m, int a, int b, int c);
void mesh_f4(Mesh *m, int a, int b, int c, int d);
void mesh_end(Mesh *m);
// Box-like solid: bottom rectangle at y0, top rectangle at y1 (each x/z extents). Convex.
void mesh_frustum(Mesh *m, float bx0, float bx1, float bz0, float bz1, float y0,
                  float tx0, float tx1, float tz0, float tz1, float y1);

enum { MESH_WIRE = 1, MESH_NOFILL_FOG = 2 };
void gfx_mesh(const Mesh *m, V3 pos, const Mat3 &rot, float scale, uint16_t edge, uint16_t face, int flags);
