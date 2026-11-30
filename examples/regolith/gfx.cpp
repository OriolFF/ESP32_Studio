// gfx.cpp - software rasterizer (see gfx.h).
#include "gfx.h"
#include <string.h>

Camera g_cam;
int g_w = GFX_MAX_W, g_h = GFX_MAX_H;
uint16_t g_fb[GFX_MAX_W * GFX_MAX_H];
float g_zb[GFX_MAX_W * GFX_MAX_H];
float g_fog_start = 80.0f, g_fog_end = 320.0f;
uint16_t g_fog_col = 0;
int g_render_mode = 0;
int g_tris_drawn, g_lines_drawn;

static const float kLightX = -0.45f, kLightY = 0.75f, kLightZ = -0.48f; // normalised below

Mat3 mat_yaw(float yaw) {
    float c = cosf(yaw), s = sinf(yaw);
    Mat3 r = {{c, 0, s, 0, 1, 0, -s, 0, c}};
    return r;
}

Mat3 mat_ypr(float yaw, float pitch, float roll) {
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch), cr = cosf(roll), sr = sinf(roll);
    // R = Ryaw * Rpitch(x) * Rroll(z)
    Mat3 Y = {{cy, 0, sy, 0, 1, 0, -sy, 0, cy}};
    Mat3 P = {{1, 0, 0, 0, cp, -sp, 0, sp, cp}};
    Mat3 Rr = {{cr, -sr, 0, sr, cr, 0, 0, 0, 1}};
    Mat3 T, out;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            T.m[i * 3 + j] = P.m[i * 3] * Rr.m[j] + P.m[i * 3 + 1] * Rr.m[3 + j] + P.m[i * 3 + 2] * Rr.m[6 + j];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            out.m[i * 3 + j] = Y.m[i * 3] * T.m[j] + Y.m[i * 3 + 1] * T.m[3 + j] + Y.m[i * 3 + 2] * T.m[6 + j];
    return out;
}

void gfx_init(void) {
    g_w = e32_screen_w();
    g_h = e32_screen_h();
    if (g_w > GFX_MAX_W) g_w = GFX_MAX_W;
    if (g_h > GFX_MAX_H) g_h = GFX_MAX_H;
}

void gfx_camera(float x, float y, float z, float yaw, float pitch, float fov_deg, float ox, float oy) {
    Camera &c = g_cam;
    c.x = x; c.y = y; c.z = z; c.yaw = yaw; c.pitch = pitch;
    c.f = (g_w * 0.5f) / tanf(fov_deg * 0.5f * 3.14159265f / 180.0f);
    c.cx = g_w * 0.5f + ox;
    c.cy = g_h * 0.5f + oy;
    c.cyw = cosf(yaw); c.syw = sinf(yaw);
    c.cp = cosf(pitch); c.sp = sinf(pitch);
    c.horizon = c.cy - c.f * c.sp / c.cp;
}

V3 gfx_to_cam(V3 w) {
    const Camera &c = g_cam;
    float dx = w.x - c.x, dy = w.y - c.y, dz = w.z - c.z;
    float x = dx * c.cyw - dz * c.syw;
    float z = dx * c.syw + dz * c.cyw;
    return v3(x, dy * c.cp + z * c.sp, -dy * c.sp + z * c.cp);
}

bool gfx_project(V3 c, float *sx, float *sy) {
    if (c.z < NEAR_Z) return false;
    *sx = g_cam.cx + g_cam.f * c.x / c.z;
    *sy = g_cam.cy - g_cam.f * c.y / c.z;
    return true;
}

void gfx_clear_z(void) { memset(g_zb, 0, sizeof(float) * (size_t)g_w * (size_t)g_h); }

int gfx_fog_k(float d) {
    if (d <= g_fog_start) return 256;
    if (d >= g_fog_end) return 0;
    return (int)(256.0f * (g_fog_end - d) / (g_fog_end - g_fog_start));
}

// ---- triangles ----
static int s_shadow_k = -1; // >= 0: darken mode (shade factor)
static void tri_raster(float x0, float y0, float z0, float x1, float y1, float z1, float x2, float y2, float z2, uint16_t col) {
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area > -1e-3f && area < 1e-3f) return;
    if (area < 0) {
        float t;
        t = x1; x1 = x2; x2 = t;
        t = y1; y1 = y2; y2 = t;
        t = z1; z1 = z2; z2 = t;
        area = -area;
    }
    float fminx = fminf(x0, fminf(x1, x2)), fmaxx = fmaxf(x0, fmaxf(x1, x2));
    float fminy = fminf(y0, fminf(y1, y2)), fmaxy = fmaxf(y0, fmaxf(y1, y2));
    if (fmaxx < 0 || fmaxy < 0 || fminx >= g_w || fminy >= g_h) return;
    int minx = (int)floorf(fminx), maxx = (int)ceilf(fmaxx), miny = (int)floorf(fminy), maxy = (int)ceilf(fmaxy);
    if (minx < 0) minx = 0;
    if (miny < 0) miny = 0;
    if (maxx > g_w - 1) maxx = g_w - 1;
    if (maxy > g_h - 1) maxy = g_h - 1;
    if (minx > maxx || miny > maxy) return;
    g_tris_drawn++;
    float inv = 1.0f / area;
    // Edge functions; w0 weights v0 (edge v1->v2), w1 weights v1 (edge v2->v0), w2 weights v2 (v0->v1).
    float A0 = -(y2 - y1), B0 = (x2 - x1);
    float A1 = -(y0 - y2), B1 = (x0 - x2);
    float A2 = -(y1 - y0), B2 = (x1 - x0);
    float px = minx + 0.5f, py = miny + 0.5f;
    float w0r = B0 * (py - y1) + A0 * (px - x1);
    float w1r = B1 * (py - y2) + A1 * (px - x2);
    float w2r = B2 * (py - y0) + A2 * (px - x0);
    // 1/z as a plane in screen space
    float zA = (A0 * z0 + A1 * z1 + A2 * z2) * inv;
    for (int y = miny; y <= maxy; y++) {
        float w0 = w0r, w1 = w1r, w2 = w2r;
        int x = minx;
        // skip to the first covered pixel
        while (x <= maxx && (w0 < 0 || w1 < 0 || w2 < 0)) { w0 += A0; w1 += A1; w2 += A2; x++; }
        if (x <= maxx) {
            float iz = (w0 * z0 + w1 * z1 + w2 * z2) * inv;
            uint16_t *frow = g_fb + y * g_w;
            float *zrow = g_zb + y * g_w;
            while (x <= maxx && w0 >= 0 && w1 >= 0 && w2 >= 0) {
                if (s_shadow_k >= 0) { if (iz >= zrow[x] * 0.993f) frow[x] = shade(frow[x], s_shadow_k); }
                else if (iz > zrow[x]) { zrow[x] = iz; frow[x] = col; }
                w0 += A0; w1 += A1; w2 += A2; iz += zA; x++;
            }
        }
        w0r += B0; w1r += B1; w2r += B2;
    }
}

void gfx_poly(const V3 *p, int n, uint16_t col) {
    V3 c[12];
    int m = 0;
    for (int i = 0; i < n && m < 10; i++) {
        V3 a = p[i], b = p[(i + 1) % n];
        bool ina = a.z >= NEAR_Z, inb = b.z >= NEAR_Z;
        if (ina) c[m++] = a;
        if (ina != inb) {
            float t = (NEAR_Z - a.z) / (b.z - a.z);
            c[m] = a + (b - a) * t;
            c[m].z = NEAR_Z;
            m++;
        }
    }
    if (m < 3) return;
    float sx[12], sy[12], iz[12];
    for (int i = 0; i < m; i++) {
        float inz = 1.0f / c[i].z;
        sx[i] = g_cam.cx + g_cam.f * c[i].x * inz;
        sy[i] = g_cam.cy - g_cam.f * c[i].y * inz;
        iz[i] = inz;
    }
    for (int i = 1; i + 1 < m; i++)
        tri_raster(sx[0], sy[0], iz[0], sx[i], sy[i], iz[i], sx[i + 1], sy[i + 1], iz[i + 1], col);
}

void gfx_poly_shadow(const V3 *p, int n, int k) {
    s_shadow_k = k;
    gfx_poly(p, n, 0);
    s_shadow_k = -1;
}

// ---- lines ----
static inline bool lb_clip(float p, float q, float &t0, float &t1) {
    if (p == 0) return q >= 0;
    float r = q / p;
    if (p < 0) { if (r > t1) return false; if (r > t0) t0 = r; }
    else { if (r < t0) return false; if (r < t1) t1 = r; }
    return true;
}

static inline void plot_glow(int idx, uint16_t c, float iz, bool zt) {
    if (zt && iz < g_zb[idx] * 0.985f) return;
    if (luma(c) > luma(g_fb[idx])) g_fb[idx] = c;
}

void gfx_line(V3 a, V3 b, uint16_t col, int flags) {
    if (a.z < NEAR_Z && b.z < NEAR_Z) return;
    if (a.z < NEAR_Z) { float t = (NEAR_Z - a.z) / (b.z - a.z); a = a + (b - a) * t; a.z = NEAR_Z; }
    if (b.z < NEAR_Z) { float t = (NEAR_Z - b.z) / (a.z - b.z); b = b + (a - b) * t; b.z = NEAR_Z; }
    float iza = 1.0f / a.z, izb = 1.0f / b.z;
    float x0 = g_cam.cx + g_cam.f * a.x * iza, y0 = g_cam.cy - g_cam.f * a.y * iza;
    float x1 = g_cam.cx + g_cam.f * b.x * izb, y1 = g_cam.cy - g_cam.f * b.y * izb;
    float dx = x1 - x0, dy = y1 - y0, t0 = 0, t1 = 1;
    if (!lb_clip(-dx, x0, t0, t1) || !lb_clip(dx, (g_w - 1) - x0, t0, t1) ||
        !lb_clip(-dy, y0, t0, t1) || !lb_clip(dy, (g_h - 1) - y0, t0, t1)) return;
    float ax = x0 + dx * t0, ay = y0 + dy * t0, az = iza + (izb - iza) * t0;
    float bx = x0 + dx * t1, by = y0 + dy * t1, bz = iza + (izb - iza) * t1;
    float ddx = bx - ax, ddy = by - ay;
    int n = (int)fmaxf(fabsf(ddx), fabsf(ddy)) + 1;
    if (n > 4000) return;
    g_lines_drawn++;
    float sx = ddx / n, sy = ddy / n, sz = (bz - az) / n;
    bool xmajor = fabsf(ddx) >= fabsf(ddy);
    bool zt = (flags & L_Z) != 0;
    bool fog = (flags & L_FOG) != 0;
    bool glow = (flags & L_GLOW) != 0;
    uint16_t halo = shade(col, 110);
    float x = ax, y = ay, z = az;
    for (int i = 0; i <= n; i++, x += sx, y += sy, z += sz) {
        int px = (int)(x + 0.5f), py = (int)(y + 0.5f);
        if ((unsigned)px >= (unsigned)g_w || (unsigned)py >= (unsigned)g_h) continue;
        int idx = py * g_w + px;
        if (zt && z < g_zb[idx] * 0.985f) continue;
        uint16_t c = col, h = halo;
        if (fog) { int k = gfx_fog_k(1.0f / z); c = mixc(g_fog_col, col, k); h = shade(halo, k); }
        g_fb[idx] = c;
        if (glow) {
            if (xmajor) { if (py + 1 < g_h) plot_glow(idx + g_w, h, z, zt); if (py > 0) plot_glow(idx - g_w, shade(h, 120), z, zt); }
            else { if (px + 1 < g_w) plot_glow(idx + 1, h, z, zt); if (px > 0) plot_glow(idx - 1, shade(h, 120), z, zt); }
        }
    }
}

void gfx_dot(V3 c, uint16_t col, int size, int flags) {
    float sx, sy;
    if (!gfx_project(c, &sx, &sy)) return;
    float iz = 1.0f / c.z;
    int x0 = (int)(sx - size * 0.5f + 0.5f), y0 = (int)(sy - size * 0.5f + 0.5f);
    if (flags & L_FOG) col = mixc(g_fog_col, col, gfx_fog_k(c.z));
    for (int y = y0; y < y0 + size; y++) {
        if ((unsigned)y >= (unsigned)g_h) continue;
        for (int x = x0; x < x0 + size; x++) {
            if ((unsigned)x >= (unsigned)g_w) continue;
            int idx = y * g_w + x;
            if ((flags & L_Z) && iz < g_zb[idx] * 0.985f) continue;
            g_fb[idx] = col;
        }
    }
}

void gfx_line2d(int x0, int y0, int x1, int y1, uint16_t col) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, guard = 0;
    for (;;) {
        if ((unsigned)x0 < (unsigned)g_w && (unsigned)y0 < (unsigned)g_h) g_fb[y0 * g_w + x0] = col;
        if ((x0 == x1 && y0 == y1) || ++guard > 4000) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_fill_circle2d(int cx, int cy, int r, uint16_t col) {
    for (int y = -r; y <= r; y++) {
        int yy = cy + y;
        if ((unsigned)yy >= (unsigned)g_h) continue;
        int hw = (int)sqrtf((float)(r * r - y * y));
        int xa = cx - hw, xb = cx + hw;
        if (xa < 0) xa = 0;
        if (xb > g_w - 1) xb = g_w - 1;
        uint16_t *row = g_fb + yy * g_w;
        for (int x = xa; x <= xb; x++) row[x] = col;
    }
}

void gfx_present(void) {
    static e32_image img;
    img.w = (uint16_t)g_w;
    img.h = (uint16_t)g_h;
    img.format = E32_FMT_RGB565;
    img.reserved = 0;
    img.pixels = g_fb;
    img.palette = 0;
    img.transparent = E32_NO_TRANSPARENT;
    e32_invalidate();
    e32_blit(&img, 0, 0, E32_FLIP_NONE);
}

// ---- meshes ----
void mesh_begin(Mesh *m) { memset(m, 0, sizeof *m); }

int mesh_v(Mesh *m, float x, float y, float z) {
    if (m->nv >= MESH_MAX_V) return m->nv - 1;
    m->v[m->nv] = v3(x, y, z);
    return m->nv++;
}

static void mesh_edge(Mesh *m, int a, int b) {
    if (a > b) { int t = a; a = b; b = t; }
    for (int i = 0; i < m->ne; i++)
        if (m->e[i][0] == a && m->e[i][1] == b) return;
    if (m->ne >= MESH_MAX_E) return;
    m->e[m->ne][0] = (uint8_t)a;
    m->e[m->ne][1] = (uint8_t)b;
    m->ne++;
}

static void mesh_face(Mesh *m, int n, const int *idx) {
    if (m->nf >= MESH_MAX_F) return;
    m->fn[m->nf] = (uint8_t)n;
    for (int i = 0; i < n; i++) {
        m->f[m->nf][i] = (uint8_t)idx[i];
        mesh_edge(m, idx[i], idx[(i + 1) % n]);
    }
    m->nf++;
}

void mesh_f3(Mesh *m, int a, int b, int c) { int i[3] = {a, b, c}; mesh_face(m, 3, i); }
void mesh_f4(Mesh *m, int a, int b, int c, int d) { int i[4] = {a, b, c, d}; mesh_face(m, 4, i); }

void mesh_end(Mesh *m) {
    V3 cen = v3(0, 0, 0);
    for (int i = 0; i < m->nv; i++) cen = cen + m->v[i];
    cen = cen * (1.0f / (m->nv ? m->nv : 1));
    m->radius = 0;
    for (int i = 0; i < m->nv; i++) {
        float r = sqrtf(dot(m->v[i], m->v[i]));
        if (r > m->radius) m->radius = r;
    }
    for (int f = 0; f < m->nf; f++) {
        V3 a = m->v[m->f[f][0]], b = m->v[m->f[f][1]], c = m->v[m->f[f][2]];
        V3 n = vnorm(cross(b - a, c - a));
        V3 fc = v3(0, 0, 0);
        for (int i = 0; i < m->fn[f]; i++) fc = fc + m->v[m->f[f][i]];
        fc = fc * (1.0f / m->fn[f]);
        if (dot(n, fc - cen) < 0) n = n * -1.0f; // the meshes are convex: point normals outward
        m->n[f] = n;
    }
}

void mesh_frustum(Mesh *m, float bx0, float bx1, float bz0, float bz1, float y0,
                  float tx0, float tx1, float tz0, float tz1, float y1) {
    int b0 = mesh_v(m, bx0, y0, bz0), b1 = mesh_v(m, bx1, y0, bz0), b2 = mesh_v(m, bx1, y0, bz1), b3 = mesh_v(m, bx0, y0, bz1);
    int t0 = mesh_v(m, tx0, y1, tz0), t1 = mesh_v(m, tx1, y1, tz0), t2 = mesh_v(m, tx1, y1, tz1), t3 = mesh_v(m, tx0, y1, tz1);
    mesh_f4(m, b0, b1, b2, b3);
    mesh_f4(m, t0, t1, t2, t3);
    mesh_f4(m, b0, b1, t1, t0);
    mesh_f4(m, b1, b2, t2, t1);
    mesh_f4(m, b2, b3, t3, t2);
    mesh_f4(m, b3, b0, t0, t3);
}

void gfx_mesh(const Mesh *m, V3 pos, const Mat3 &rot, float scale, uint16_t edge, uint16_t face, int flags) {
    V3 cc = gfx_to_cam(pos);
    float rad = m->radius * scale;
    if (cc.z + rad < NEAR_Z) return;
    float zf = cc.z + rad;                       // cull outside the side/top/bottom planes
    if (fabsf(cc.x) - rad > zf * (g_cam.cx + 2) / g_cam.f + rad) return;
    if (cc.z - rad > g_fog_end) return;
    V3 cv[MESH_MAX_V], wv[MESH_MAX_V];
    for (int i = 0; i < m->nv; i++) {
        wv[i] = pos + mat_mul(rot, m->v[i] * scale);
        cv[i] = gfx_to_cam(wv[i]);
    }
    float dist = cc.z > 0 ? cc.z : 0;
    int fogk = gfx_fog_k(dist);
    V3 eye = v3(g_cam.x, g_cam.y, g_cam.z);
    static V3 L = vnorm(v3(kLightX, kLightY, kLightZ));
    if (!(flags & MESH_WIRE)) {
        for (int f = 0; f < m->nf; f++) {
            V3 nw = mat_mul(rot, m->n[f]);
            if (dot(nw, wv[m->f[f][0]] - eye) >= 0) continue; // back face
            uint16_t c;
            if (g_render_mode == 1) {
                c = 0;
            } else {
                float lit = 0.25f + 0.75f * fmaxf(0.0f, dot(nw, L));
                int k = (int)(lit * (g_render_mode == 2 ? 256 : 200));
                c = mixc(g_fog_col, shade(face, k), fogk);
            }
            V3 p[5];
            for (int i = 0; i < m->fn[f]; i++) p[i] = cv[m->f[f][i]];
            gfx_poly(p, m->fn[f], c);
        }
    }
    uint16_t ec = mixc(g_fog_col, g_render_mode == 2 ? shade(edge, 170) : edge, fogk);
    int lf = L_Z | (dist < 45 ? L_GLOW : 0);
    for (int i = 0; i < m->ne; i++) gfx_line(cv[m->e[i][0]], cv[m->e[i][1]], ec, lf);
}
