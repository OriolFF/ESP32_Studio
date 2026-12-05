// world.cpp - the moon surface: a deformable heightmap with craters, mesas, pads, lava and
// geysers, its lighting, a minimap, and a chunked renderer (frustum culled, back-face
// culled, fogged; vector grid lines depth-tested against the filled surface).
#include "game.h"
#include <string.h>
#include <stdlib.h>

// heights: floats on the full build; 1/16 m fixed point on the lite (ESP32) build to save RAM
#if GFX_LITE
static int16_t *g_th; // heap (see world_generate)
static inline float HGET(int k) { return g_th[k] * (1.0f / 16); }
static inline void HSET(int k, float v) { g_th[k] = (int16_t)clampf(v * 16 + (v >= 0 ? 0.5f : -0.5f), -32000, 32000); }
#else
static float g_th[TN * TN];
static inline float HGET(int k) { return g_th[k]; }
static inline void HSET(int k, float v) { g_th[k] = v; }
uint16_t g_minimap[MM * MM];
#endif
float g_lava_level = -1e9f;
V3 g_sun;
Pad g_pad[MAX_PAD];
int g_npad;
Vent g_vent[MAX_VENT];
int g_nvent;

#if !GFX_LITE
#define NTRI ((TN - 1) * (TN - 1) * 2)
static uint8_t s_tlit[NTRI];   // lighting * albedo, 0..255
static uint8_t s_tlava[NTRI];
static uint16_t s_tcol[NTRI];
static bool s_cols_dirty = true;
static int s_cols_mode = -1;
static float s_cmin[TNCH * TNCH], s_cmax[TNCH * TNCH];
#endif
static uint32_t s_nseed, s_wr;

static inline float H(int i, int j) { return HGET(j * TN + i); }
#if !GFX_LITE
static inline int tri_idx(int i, int j) { return (j * (TN - 1) + i) * 2; }
#endif

// ---------------------------------------------------------------- noise
static float hashf(int x, int y) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + s_nseed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return (h & 0xFFFFFF) / 16777215.0f;
}
static float vnoise(float x, float y) {
    float fx = floorf(x), fy = floorf(y);
    int xi = (int)fx, yi = (int)fy;
    float tx = x - fx, ty = y - fy;
    tx = tx * tx * (3 - 2 * tx);
    ty = ty * ty * (3 - 2 * ty);
    float a = hashf(xi, yi), b = hashf(xi + 1, yi), c = hashf(xi, yi + 1), d = hashf(xi + 1, yi + 1);
    return a + (b - a) * tx + (c - a) * ty + (a - b - c + d) * tx * ty;
}
static float fbm(float x, float y, int oct) {
    float s = 0, amp = 0.5f, norm = 0;
    for (int i = 0; i < oct; i++) {
        s += amp * vnoise(x, y);
        norm += amp;
        x = x * 2.03f + 17.1f;
        y = y * 2.03f - 9.7f;
        amp *= 0.5f;
    }
    return s / norm;
}
static float wrand(void) { s_wr = s_wr * 1664525u + 1013904223u; return (s_wr >> 8) / 16777216.0f; }

// ---------------------------------------------------------------- queries
float terrain_h(float x, float z) {
    float gx = clampf(x / TC, 0, TN - 1.001f), gz = clampf(z / TC, 0, TN - 1.001f);
    int i = (int)gx, j = (int)gz;
    float fx = gx - i, fz = gz - j;
    float h00 = H(i, j), h10 = H(i + 1, j), h01 = H(i, j + 1), h11 = H(i + 1, j + 1);
    if (fx > fz) return h00 + fx * (h10 - h00) + fz * (h11 - h10);
    return h00 + fz * (h01 - h00) + fx * (h11 - h01);
}

V3 terrain_normal(float x, float z) {
    float gx = clampf(x / TC, 0, TN - 1.001f), gz = clampf(z / TC, 0, TN - 1.001f);
    int i = (int)gx, j = (int)gz;
    float h00 = H(i, j), h10 = H(i + 1, j), h01 = H(i, j + 1), h11 = H(i + 1, j + 1);
    if (gx - i > gz - j) return vnorm(v3(h00 - h10, TC, h10 - h11));
    return vnorm(v3(h01 - h11, TC, h00 - h01));
}

bool terrain_is_lava(float x, float z) {
    if (g_lava_level < -1e8f) return false;
#if GFX_LITE
    return terrain_h(x, z) <= g_lava_level + 0.05f;
#else
    float gx = clampf(x / TC, 0, TN - 1.001f), gz = clampf(z / TC, 0, TN - 1.001f);
    int i = (int)gx, j = (int)gz;
    return s_tlava[tri_idx(i, j) + (gx - i > gz - j ? 0 : 1)] != 0;
#endif
}

#if !GFX_LITE
// ---------------------------------------------------------------- shading
static void shade_rect(int i0, int j0, int i1, int j1) {
    if (i0 < 0) i0 = 0;
    if (j0 < 0) j0 = 0;
    if (i1 > TN - 2) i1 = TN - 2;
    if (j1 > TN - 2) j1 = TN - 2;
    for (int j = j0; j <= j1; j++)
        for (int i = i0; i <= i1; i++) {
            float h00 = H(i, j), h10 = H(i + 1, j), h01 = H(i, j + 1), h11 = H(i + 1, j + 1);
            V3 n[2] = {vnorm(v3(h00 - h10, TC, h10 - h11)), vnorm(v3(h01 - h11, TC, h00 - h01))};
            float alb = 0.78f + 0.34f * vnoise(i * 0.31f + 3.3f, j * 0.31f - 1.7f);
            for (int k = 0; k < 2; k++) {
                float l = 0.13f + 0.87f * fmaxf(0.0f, dot(n[k], g_sun));
                float jit = 0.94f + 0.12f * hashf(i * 2 + k, j + 999);
                int v = (int)(l * alb * jit * 255.0f);
                int t = tri_idx(i, j) + k;
                s_tlit[t] = (uint8_t)(v > 255 ? 255 : v);
                bool lava = false;
                if (g_lava_level > -1e8f) {
                    float m = k == 0 ? fmaxf(h00, fmaxf(h10, h11)) : fmaxf(h00, fmaxf(h01, h11));
                    lava = m <= g_lava_level + 0.01f;
                }
                s_tlava[t] = lava;
            }
        }
    s_cols_dirty = true;
}

static void chunk_bounds(int ci, int cj) {
    int i0 = ci * TCHUNK, j0 = cj * TCHUNK;
    int i1 = i0 + TCHUNK > TN - 1 ? TN - 1 : i0 + TCHUNK, j1 = j0 + TCHUNK > TN - 1 ? TN - 1 : j0 + TCHUNK;
    float mn = 1e9f, mx = -1e9f;
    for (int j = j0; j <= j1; j++)
        for (int i = i0; i <= i1; i++) {
            float h = H(i, j);
            if (h < mn) mn = h;
            if (h > mx) mx = h;
        }
    s_cmin[cj * TNCH + ci] = mn;
    s_cmax[cj * TNCH + ci] = mx;
}

void terrain_colors_dirty(void) { s_cols_dirty = true; }

static void build_colors(void) {
    int mode = g_render_mode;
    for (int t = 0; t < NTRI; t++) {
        int l = s_tlit[t];
        uint16_t c;
        if (mode == 0) c = shade(g_md.face, l * 190 >> 8);
        else if (mode == 1) c = shade(g_md.face, l * 34 >> 8);
        else c = shade(g_md.face, l);
        s_tcol[t] = c;
    }
    s_cols_dirty = false;
    s_cols_mode = mode;
}

void minimap_build(void) {
    float lo = 1e9f, hi = -1e9f;
    for (int y = 0; y < MM; y++)
        for (int x = 0; x < MM; x++) {
            float h = terrain_h((x + 0.5f) * TSIZE / MM, (y + 0.5f) * TSIZE / MM);
            if (h < lo) lo = h;
            if (h > hi) hi = h;
        }
    if (hi - lo < 1) hi = lo + 1;
    if (hi > lo + 60) hi = lo + 60; // the rim mountains saturate
    for (int y = 0; y < MM; y++)
        for (int x = 0; x < MM; x++) {
            float wx = (x + 0.5f) * TSIZE / MM, wz = (y + 0.5f) * TSIZE / MM;
            uint16_t c;
            if (terrain_is_lava(wx, wz)) {
                c = rgb(200, 70, 10);
            } else {
                float h = clampf((terrain_h(wx, wz) - lo) / (hi - lo), 0, 1);
                V3 n = terrain_normal(wx, wz);
                float l = 0.35f + 0.65f * fmaxf(0.0f, dot(n, g_sun));
                c = shade(g_md.face, (int)((0.25f + 0.6f * h) * l * 256));
            }
            g_minimap[(MM - 1 - y) * MM + x] = c; // north (+z) up
        }
}

#else
void terrain_colors_dirty(void) {}
void minimap_build(void) {}
#endif

// ---------------------------------------------------------------- shaping
static void after_edit(float x, float z, float r) {
#if GFX_LITE
    (void)x; (void)z; (void)r;
#else
    int i0 = (int)((x - r) / TC) - 1, i1 = (int)((x + r) / TC) + 1;
    int j0 = (int)((z - r) / TC) - 1, j1 = (int)((z + r) / TC) + 1;
    shade_rect(i0, j0, i1, j1);
    for (int cj = 0; cj < TNCH; cj++)
        for (int ci = 0; ci < TNCH; ci++) {
            int a0 = ci * TCHUNK, b0 = cj * TCHUNK;
            if (a0 + TCHUNK < i0 || a0 > i1 || b0 + TCHUNK < j0 || b0 > j1) continue;
            chunk_bounds(ci, cj);
        }
#endif
}

template <typename F> static void edit_cells(float x, float z, float r, F f) {
    int i0 = (int)((x - r) / TC), i1 = (int)((x + r) / TC) + 1;
    int j0 = (int)((z - r) / TC), j1 = (int)((z + r) / TC) + 1;
    if (i0 < 0) i0 = 0;
    if (j0 < 0) j0 = 0;
    if (i1 > TN - 1) i1 = TN - 1;
    if (j1 > TN - 1) j1 = TN - 1;
    for (int j = j0; j <= j1; j++)
        for (int i = i0; i <= i1; i++) {
            float d = dist2d(x, z, i * TC, j * TC);
            if (d > r) continue;
            float h = HGET(j * TN + i);
            f(h, d);
            HSET(j * TN + i, h);
        }
}

static void crater_raw(float x, float z, float R, float depth) {
    edit_cells(x, z, R * 1.6f, [&](float &h, float dd) {
        float d = dd / R;
        if (d < 1) h += depth * (d * d - 1) + depth * 0.25f * d * d * d * d;
        else { float e = (d - 1) / 0.22f; h += depth * 0.25f * expf(-e * e); }
    });
}

static inline float smooth01(float t) { t = clampf(t, 0, 1); return t * t * (3 - 2 * t); }

static void flatten(float x, float z, float r, float blend, float y) {
    edit_cells(x, z, r + blend, [&](float &h, float d) {
        float t = d <= r ? 1.0f : 1.0f - smooth01((d - r) / blend);
        h += (y - h) * t;
    });
}

static float avg_h(float x, float z, float r) {
    float s = 0;
    int n = 0;
    edit_cells(x, z, r, [&](float &h, float) { s += h; n++; });
    return n ? s / n : terrain_h(x, z);
}

void terrain_crater(float x, float z, float r, float depth) {
    crater_raw(x, z, r, depth);
    if (g_lava_level > -1e8f)
        edit_cells(x, z, r * 1.7f, [&](float &h, float) { if (h < g_lava_level) h = g_lava_level; });
    after_edit(x, z, r * 1.7f);
}

// ---------------------------------------------------------------- generation
void world_generate(int level, uint32_t seed) {
#if GFX_LITE
    if (!g_th) g_th = (int16_t *)calloc(TN * TN, sizeof(int16_t));
    if (!g_th) { e32_log("world: out of memory"); return; }
#endif
    s_nseed = seed;
    s_wr = seed * 2654435761u + 12345u;
    g_lava_level = -1e9f;
    g_sun = vnorm(v3(-0.62f, 0.42f + 0.06f * (level % 3), 0.38f));
    const float cx = TSIZE * 0.5f, cz = TSIZE * 0.5f;
    for (int j = 0; j < TN; j++)
        for (int i = 0; i < TN; i++) {
            float x = i * TC, z = j * TC;
            float n = fbm(x / 150.0f, z / 150.0f, 5);
            float r = fbm(x / 38.0f + 40, z / 38.0f - 11, 3);
            float h = (n - 0.5f) * g_md.relief + (r - 0.5f) * 6.0f;
            if (g_md.vents) { // ice moon: ridged pressure ridges
                float q = vnoise(x / 60.0f + 7, z / 60.0f + 3);
                h += (1 - fabsf(2 * q - 1)) * 9.0f;
            }
            float d = dist2d(x, z, cx, cz);
            if (d > 200) { float k = (d - 200) / 40.0f; h += fminf(k * k * 30.0f, 170.0f); }
            HSET(j * TN + i, h);
        }
    for (int c = 0; c < g_md.craters; c++) {
        float x = 20 + wrand() * (TSIZE - 40), z = 20 + wrand() * (TSIZE - 40);
        float R = 5 + 38 * powf(wrand(), 2.5f);
        crater_raw(x, z, R, R * (0.22f + 0.15f * wrand()));
    }

    // pads: the base near the middle, crew pads scattered around it
    g_npad = 0;
    float ba = wrand() * 2 * PI_F;
    Pad &base = g_pad[g_npad++];
    memset(&base, 0, sizeof base);
    base.type = PAD_BASE;
    base.x = cx + sinf(ba) * 18;
    base.z = cz + cosf(ba) * 18;
    base.r = 7;
    int want = g_md.pads < MAX_PAD - 1 ? g_md.pads : MAX_PAD - 1;
    for (int k = 0; k < want; k++) {
        float bx = 0, bz = 0;
        for (int tries = 0; tries < 300; tries++) {
            float a = wrand() * 2 * PI_F, d = 60 + wrand() * 125;
            bx = cx + sinf(a) * d;
            bz = cz + cosf(a) * d;
            bool ok = true;
            for (int p = 0; p < g_npad; p++)
                if (dist2d(bx, bz, g_pad[p].x, g_pad[p].z) < 58) ok = false;
            if (ok) break;
        }
        Pad &p = g_pad[g_npad++];
        memset(&p, 0, sizeof p);
        p.type = PAD_CREW;
        p.x = bx;
        p.z = bz;
        p.r = 6;
        p.crew = 1 + (int)(wrand() * 3);
        p.o2 = (150 + 30 * k + wrand() * 60) * clampf(g_md.grav / 3.0f, 1.0f, 1.5f); // heavy moons: slower trips, more air
    }
    for (int k = 0; k < g_npad; k++) {
        Pad &p = g_pad[k];
        p.domeYaw = wrand() * 2 * PI_F;
        float off = p.r + (p.type == PAD_BASE ? 7.5f : 4.5f);
        p.domeX = p.x + sinf(p.domeYaw) * off;
        p.domeZ = p.z + cosf(p.domeYaw) * off;
        float mx = (p.x + p.domeX) * 0.5f, mz = (p.z + p.domeZ) * 0.5f;
        // on the coarse ESP32 grid, flatten one cell further so every triangle under the pad is level
        float rr = off * 0.5f + (p.type == PAD_BASE ? 8.0f : 5.0f) + (GFX_LITE ? TC * 1.2f : 0.0f);
        if (p.type == PAD_CREW && wrand() < g_md.mesa) {
            float top = avg_h(mx, mz, rr) + 12 + wrand() * 10;
            flatten(mx, mz, rr, 7, top); // steep sided plateau
        } else {
            flatten(mx, mz, rr, 12, avg_h(mx, mz, rr));
        }
    }

    if (g_md.lava) {
        // flood the lowest ~30% of the interior; lift any pad that would drown
        static float samp[400];
        int n = 0;
        for (int k = 0; k < 400; k++) {
            float a = wrand() * 2 * PI_F, d = wrand() * 190;
            samp[n++] = terrain_h(cx + sinf(a) * d, cz + cosf(a) * d);
        }
        for (int a = 1; a < n; a++) { // insertion sort, 400 items once per level
            float v = samp[a];
            int b = a - 1;
            while (b >= 0 && samp[b] > v) { samp[b + 1] = samp[b]; b--; }
            samp[b + 1] = v;
        }
        g_lava_level = samp[n * 30 / 100];
        for (int k = 0; k < g_npad; k++) {
            Pad &p = g_pad[k];
            float mx = (p.x + p.domeX) * 0.5f, mz = (p.z + p.domeZ) * 0.5f;
            float rr = dist2d(p.x, p.z, p.domeX, p.domeZ) * 0.5f + (p.type == PAD_BASE ? 8.0f : 5.0f) + (GFX_LITE ? TC * 1.2f : 0.0f);
            if (avg_h(mx, mz, rr) < g_lava_level + 3) flatten(mx, mz, rr, 7, g_lava_level + 4 + wrand() * 4);
        }
        for (int t = 0; t < TN * TN; t++) if (HGET(t) < g_lava_level) HSET(t, g_lava_level);
    }
    for (int k = 0; k < g_npad; k++) g_pad[k].y = terrain_h(g_pad[k].x, g_pad[k].z);

    g_nvent = 0;
    for (int k = 0; k < g_md.vents && g_nvent < MAX_VENT; k++) {
        for (int tries = 0; tries < 200; tries++) {
            float a = wrand() * 2 * PI_F, d = 30 + wrand() * 160;
            float x = cx + sinf(a) * d, z = cz + cosf(a) * d;
            bool ok = true;
            for (int p = 0; p < g_npad; p++)
                if (dist2d(x, z, g_pad[p].x, g_pad[p].z) < 36) ok = false;
            for (int v = 0; v < g_nvent; v++)
                if (dist2d(x, z, g_vent[v].x, g_vent[v].z) < 30) ok = false;
            if (!ok) continue;
            Vent &v = g_vent[g_nvent++];
            v.x = x; v.z = z;
            crater_raw(x, z, 4.5f, 1.6f);
            v.y = terrain_h(x, z);
            v.state = VENT_IDLE;
            v.period = 7 + wrand() * 6;
            v.t = wrand() * v.period;
            break;
        }
    }
    for (int k = 0; k < g_nvent; k++) g_vent[k].y = terrain_h(g_vent[k].x, g_vent[k].z);

#if !GFX_LITE
    shade_rect(0, 0, TN - 2, TN - 2);
    for (int cj = 0; cj < TNCH; cj++)
        for (int ci = 0; ci < TNCH; ci++) chunk_bounds(ci, cj);
#endif
    minimap_build();
}

#if !GFX_LITE
// ---------------------------------------------------------------- rendering
static inline bool sphere_out(V3 c, float rad, float tx, float ty) {
    // outside one of the four side planes x = +-tx z, y = +-ty z
    float kx = sqrtf(1 + tx * tx), ky = sqrtf(1 + ty * ty);
    if ((c.x - tx * c.z) > rad * kx) return true;
    if ((-c.x - tx * c.z) > rad * kx) return true;
    if ((c.y - ty * c.z) > rad * ky) return true;
    if ((-c.y - ty * c.z) > rad * ky) return true;
    return false;
}

void terrain_draw(void) {
    if (s_cols_dirty || s_cols_mode != g_render_mode) build_colors();
    const float R = g_fog_end;
    const float lineR = g_render_mode == 2 ? 0.0f : fminf(R, 175.0f);
    const float tx = (g_w * 0.5f + 4) / g_cam.f;
    const float ty = (fmaxf(g_cam.cy, g_h - g_cam.cy) + 4) / g_cam.f;
    const V3 eye = v3(g_cam.x, g_cam.y, g_cam.z);
    const uint16_t edge = g_md.edge;
    // lava glows and churns
    uint16_t lavaA = rgb(255, 120, 20), lavaB = rgb(150, 20, 0);
    int ci0 = (int)((g_cam.x - R) / (TC * TCHUNK)), ci1 = (int)((g_cam.x + R) / (TC * TCHUNK));
    int cj0 = (int)((g_cam.z - R) / (TC * TCHUNK)), cj1 = (int)((g_cam.z + R) / (TC * TCHUNK));
    if (ci0 < 0) ci0 = 0;
    if (cj0 < 0) cj0 = 0;
    if (ci1 > TNCH - 1) ci1 = TNCH - 1;
    if (cj1 > TNCH - 1) cj1 = TNCH - 1;
    static V3 cv[(TCHUNK + 1) * (TCHUNK + 1)];
    for (int cj = cj0; cj <= cj1; cj++)
        for (int ci = ci0; ci <= ci1; ci++) {
            int i0 = ci * TCHUNK, j0 = cj * TCHUNK;
            int ni = i0 + TCHUNK > TN - 1 ? TN - 1 - i0 : TCHUNK, nj = j0 + TCHUNK > TN - 1 ? TN - 1 - j0 : TCHUNK;
            float mn = s_cmin[cj * TNCH + ci], mx = s_cmax[cj * TNCH + ci];
            float half = ni * TC * 0.5f;
            V3 cen = v3(i0 * TC + half, (mn + mx) * 0.5f, j0 * TC + nj * TC * 0.5f);
            float rad = sqrtf(2 * half * half + (mx - mn) * (mx - mn) * 0.25f);
            V3 cc = gfx_to_cam(cen);
            if (cc.z + rad < NEAR_Z || cc.z - rad > R) continue;
            if (sphere_out(cc, rad, tx, ty)) continue;
            for (int b = 0; b <= nj; b++)
                for (int a = 0; a <= ni; a++)
                    cv[b * (TCHUNK + 1) + a] = gfx_to_cam(v3((i0 + a) * TC, H(i0 + a, j0 + b), (j0 + b) * TC));
            for (int b = 0; b < nj; b++)
                for (int a = 0; a < ni; a++) {
                    int i = i0 + a, j = j0 + b;
                    const V3 &c00 = cv[b * (TCHUNK + 1) + a], &c10 = cv[b * (TCHUNK + 1) + a + 1];
                    const V3 &c01 = cv[(b + 1) * (TCHUNK + 1) + a], &c11 = cv[(b + 1) * (TCHUNK + 1) + a + 1];
                    float zmax = fmaxf(fmaxf(c00.z, c10.z), fmaxf(c01.z, c11.z));
                    float zmin = fminf(fminf(c00.z, c10.z), fminf(c01.z, c11.z));
                    if (zmax < NEAR_Z || zmin > R) continue;
                    float h00 = H(i, j), h10 = H(i + 1, j), h01 = H(i, j + 1), h11 = H(i + 1, j + 1);
                    V3 w00 = v3(i * TC - eye.x, h00 - eye.y, j * TC - eye.z);
                    int fogk = gfx_fog_k(fmaxf(0.0f, (c00.z + c11.z) * 0.5f));
                    int t = tri_idx(i, j);
                    for (int k = 0; k < 2; k++) {
                        V3 n = k == 0 ? v3(h00 - h10, TC, h10 - h11) : v3(h01 - h11, TC, h00 - h01);
                        if (dot(n, w00) >= 0) continue; // faces away
                        uint16_t col;
                        if (s_tlava[t + k]) {
                            float w = sinf(g_time * 1.7f + i * 0.9f + j * 0.6f) + sinf(g_time * 1.1f - i * 0.4f + j * 1.3f);
                            col = mixc(lavaB, lavaA, (int)(128 + w * 60));
                            if (g_render_mode == 1) col = shade(col, 150);
                        } else {
                            col = s_tcol[t + k];
                        }
                        col = mixc(g_fog_col, col, fogk);
                        V3 p[3] = {c00, k == 0 ? c10 : c11, k == 0 ? c11 : c01};
                        gfx_poly(p, 3, col);
                    }
                }
            if (cc.z - rad > lineR) continue;
            // grid lines: every cell close by, every other line further out
            for (int b = 0; b <= nj; b++)
                for (int a = 0; a <= ni; a++) {
                    const V3 &c = cv[b * (TCHUNK + 1) + a];
                    if (c.z > lineR || c.z < -TC * 2) continue;
                    int i = i0 + a, j = j0 + b;
                    bool far = c.z > 70;
                    int k = gfx_fog_k(fmaxf(0.0f, c.z));
                    uint16_t lc = mixc(g_fog_col, edge, k);
                    if (a < ni && (!far || (j & 1) == 0)) gfx_line(c, cv[b * (TCHUNK + 1) + a + 1], lc, L_Z);
                    if (b < nj && (!far || (i & 1) == 0)) gfx_line(c, cv[(b + 1) * (TCHUNK + 1) + a], lc, L_Z);
                }
        }
}

#else // ---------------------------------------------------------------- rendering (lite)

// View range adapts to the draw list: shrinks when the terrain uses up its share of the
// budget, grows back when there is room. Cells are visited ring by ring outward from the
// camera, so whatever does not fit is the far distance (it simply fogs out).
static float s_viewR = 150;
#define TERRAIN_BYTES 8800u
#define LOD_DIST 56.0f // beyond this, lines follow a 16 m grid (a quarter of the commands)

void terrain_draw(void) {
    float camH = g_cam.y - terrain_h(g_cam.x, g_cam.z);
    int step = camH > 70 ? 3 : 1; // high up (the briefing overview): coarser and further
    float R = fminf(s_viewR * step, step > 1 ? 560.0f : 260.0f);
    g_fog_end = R;
    g_fog_start = R * 0.45f;
    const float tx = (g_w * 0.5f + 4) / g_cam.f;
    const float ty = (fmaxf(g_cam.cy, g_h - g_cam.cy) + 4) / g_cam.f;
    const V3 eye = v3(g_cam.x, g_cam.y, g_cam.z);
    const bool lines = g_gfx_pass == GFX_PASS_LINES;
    const uint32_t start = g_dl_bytes;
    const float ct = TC * step;
    uint16_t lavaA = rgb(255, 120, 20), lavaB = rgb(150, 20, 0);
    int cu = (int)(g_cam.x / ct), cv = (int)(g_cam.z / ct);
    int K = (int)(R / ct) + 1;
    bool full = false;
    for (int k = 0; k <= K && !full; k++) {
        for (int dv = -k; dv <= k && !full; dv++) {
            int span = (dv == -k || dv == k) ? 1 : 2 * k; // whole row on the ring's edges, else 2 ends
            for (int s = 0; s <= 2 * k && !full; s += span) {
                int du = -k + s;
                int i = (cu + du) * step, j = (cv + dv) * step, i2 = i + step, j2 = j + step;
                if (i < 0 || j < 0 || i2 > TN - 1 || j2 > TN - 1) continue;
                float h00 = H(i, j), h10 = H(i2, j), h01 = H(i, j2), h11 = H(i2, j2);
                V3 c00 = gfx_to_cam(v3(i * TC, h00, j * TC)), c10 = gfx_to_cam(v3(i2 * TC, h10, j * TC));
                V3 c01 = gfx_to_cam(v3(i * TC, h01, j2 * TC)), c11 = gfx_to_cam(v3(i2 * TC, h11, j2 * TC));
                float zmin = fminf(fminf(c00.z, c10.z), fminf(c01.z, c11.z));
                float zmax = fmaxf(fmaxf(c00.z, c10.z), fmaxf(c01.z, c11.z));
                if (zmax < NEAR_Z || zmin > R) continue;
                const V3 *cs[4] = {&c00, &c10, &c01, &c11};
                int l = 0, r = 0, u = 0, d = 0;
                for (int q = 0; q < 4; q++) {
                    float zz = fmaxf(cs[q]->z, NEAR_Z);
                    if (cs[q]->x < -zz * tx) l++;
                    if (cs[q]->x > zz * tx) r++;
                    if (cs[q]->y > zz * ty) u++;
                    if (cs[q]->y < -zz * ty) d++;
                }
                if (l == 4 || r == 4 || u == 4 || d == 4) continue;
                if (!lines) {
                    V3 w00 = v3(i * TC - eye.x, h00 - eye.y, j * TC - eye.z);
                    V3 nA = v3(h00 - h10, ct, h10 - h11), nB = v3(h01 - h11, ct, h00 - h01);
                    if (dot(nA, w00) < 0) { V3 p[3] = {c00, c10, c11}; gfx_poly(p, 3, 0); }
                    if (dot(nB, w00) < 0) { V3 p[3] = {c00, c11, c01}; gfx_poly(p, 3, 0); }
                    continue;
                }
                uint16_t col = g_md.edge;
                // far away: only every other grid line, each spanning two cells
                V3 ex = c10, ez = c01;
                float hx = h10, hz = h01;
                if (step == 1 && fminf(c00.z, c11.z) > LOD_DIST) {
                    if ((i | j) & 1) continue;
                    int ia = i + 2 > TN - 1 ? TN - 1 : i + 2, ja = j + 2 > TN - 1 ? TN - 1 : j + 2;
                    hx = H(ia, j); hz = H(i, ja);
                    ex = gfx_to_cam(v3(ia * TC, hx, j * TC));
                    ez = gfx_to_cam(v3(i * TC, hz, ja * TC));
                }
                bool lava = g_lava_level > -1e8f && h00 <= g_lava_level + 0.05f;
                if (lava && hx <= g_lava_level + 0.05f) {
                    float w = sinf(g_time * 1.7f + i * 0.9f + j * 0.6f);
                    gfx_line(c00, ex, mixc(lavaB, lavaA, (int)(128 + w * 100)), L_Z | L_FOG);
                } else {
                    gfx_line(c00, ex, col, L_Z | L_FOG);
                }
                if (lava && hz <= g_lava_level + 0.05f) {
                    float w = sinf(g_time * 1.3f - i * 0.5f + j * 0.8f);
                    gfx_line(c00, ez, mixc(lavaB, lavaA, (int)(128 + w * 100)), L_Z | L_FOG);
                } else {
                    gfx_line(c00, ez, col, L_Z | L_FOG);
                }
                if (g_dl_bytes - start > TERRAIN_BYTES) full = true;
            }
        }
    }
#ifdef RR_DEBUG_LITE
    static int dbg;
    if (lines && ++dbg % 300 == 0)
        e32_log("lite terrain: R=%.0f step=%d bytes=%u full=%d total=%u lines=%d", R, step, (unsigned)(g_dl_bytes - start), full, (unsigned)g_dl_bytes, g_lines_drawn);
#endif
    if (lines) {
        if (full) s_viewR = fmaxf(70.0f, s_viewR - 8);
        else if (g_dl_bytes - start < TERRAIN_BYTES * 8 / 10) s_viewR = fminf(230.0f, s_viewR + 3);
    }
}
#endif
