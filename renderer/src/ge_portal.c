/* Off-screen render target: the pause screen's Link preview. The game renders Link into a 64x112 RGBA16 image
 * (Player_DrawPause, z_player_lib.c) and draws that image as textured strips on the Equipment page; the 3DS
 * port reads its off-screen render back into that memory (gfx_3ds.c). The DS has no off-screen 3D target, so
 * Link's triangles are kept here with their clip coordinates and, when the first strip is drawn, sent again
 * mapped through the strip: a texel (u, v) of the image is a point of the strip's plane, and the image's (u, v)
 * is Link's screen position in the 64x112 viewport. Depth: the strip's layer W = d, Link between d - reserve
 * and d (layers in front of the strip, ordered as Link's own W). Out of ITCM: the pause screen only. */
#include <nds.h>
#include "ge_nds.h"
#include "ge_layer.h"

#define GX_POLYGON_ATTR 0x29
#define GX_TEXIMAGE_PARAM 0x2A
#define GX_PLTT_BASE 0x2B
#define GX_BEGIN_VTXS 0x40
#define POLY_FAR_CLIP (1 << 12)
#define POLY_1DOT_SHOW (1 << 13)
#define POLY_DEPTH_EQUAL (1 << 14)
#define PORTAL_POLY_ID 47

typedef struct {
    int32_t x, y, w; /* clip coordinates, 20.12 */
    int16_t s, t;
    uint8_t r, g, b;
} PVtx;

typedef struct {
    PVtx v[3];
    uint32_t tex, pltt;
    uint8_t cull, alpha, equal;
} PTri;

#define PORTAL_TRIS 1536
static PTri sTri[PORTAL_TRIS];
static int sCount;
static int32_t sWmin, sWmax;
int ge_portal_rec;
unsigned ge_portal_stats[2]; /* debug: triangles kept, dropped (buffer full or behind the eye) */

void ge_portal_begin(void) {
    ge_portal_rec = 1;
    sCount = 0;
    sWmin = INT32_MAX, sWmax = INT32_MIN;
    ge_portal_stats[0] = ge_portal_stats[1] = 0;
}

void ge_portal_end(void) {
    ge_portal_rec = 0;
}

void ge_portal_record(const GeVtx *a, const GeVtx *b, const GeVtx *c, int cull, int alpha31, int equal) {
    if (sCount == PORTAL_TRIS) {
        ge_portal_stats[1]++;
        return;
    }
    PTri *t = &sTri[sCount];
    const GeVtx *v[3] = {a, b, c};
    for (int i = 0; i < 3; i++) {
        int32_t q[4];
        ge_cpu_clip(v[i], q);
        if (q[3] <= 0) {
            ge_portal_stats[1]++;
            return;
        }
        PVtx *p = &t->v[i];
        p->x = q[0], p->y = q[1], p->w = q[3];
        p->s = v[i]->s, p->t = v[i]->t, p->r = v[i]->r, p->g = v[i]->g, p->b = v[i]->b;
    }
    for (int i = 0; i < 3; i++) {
        if (t->v[i].w < sWmin) sWmin = t->v[i].w;
        if (t->v[i].w > sWmax) sWmax = t->v[i].w;
    }
    t->tex = ge_nds_texparam, t->pltt = ge_nds_pltt;
    t->cull = (uint8_t)cull, t->alpha = (uint8_t)alpha31, t->equal = (uint8_t)equal;
    sCount++;
    ge_portal_stats[0]++;
}

/* texel (u, v) in 16.16 -> strip plane clip coordinates scaled by 2^20 (sM: per texel, scaled by 16) */
static int32_t sM[3][3];
static void map(int32_t u, int32_t v, int64_t p[3]) {
    for (int k = 0; k < 3; k++) p[k] = (int64_t)sM[k][0] * u + (int64_t)sM[k][1] * v + ((int64_t)sM[k][2] << 20);
}

static void emit(const int64_t p[3], int32_t w, uint8_t r, uint8_t g, uint8_t b, int16_t s, int16_t t) {
    /* clip * 2^8: W fits div64's 32-bit divisor. The strip is in front of the eye; a vertex is never skipped
     * (triples) */
    int64_t q = p[2] >> 12;
    int32_t den = q <= 0 ? 1 : q > INT32_MAX ? INT32_MAX : (int32_t)q;
    ge_vertex_clip(r, g, b, s, t, (int32_t)div64((p[0] >> 12) * w, den), (int32_t)div64((p[1] >> 12) * w, den), 0, w);
}

static uint32_t attr(int cull, int alpha31, int equal) {
    uint32_t c = cull == GE_CULL_BACK ? POLY_CULL_BACK : cull == GE_CULL_FRONT ? POLY_CULL_FRONT : POLY_CULL_NONE;
    return POLY_ALPHA(alpha31) | c | POLY_ID(PORTAL_POLY_ID) | POLY_FAR_CLIP | POLY_1DOT_SHOW |
           (equal ? POLY_DEPTH_EQUAL : 0);
}

/* The strip triangle clip[3] (the current matrices' clip coordinates) shows the target's texels uv[3] (16.16).
 * w, h: the target's size (Link's viewport); d: the strip's layer W; reserve: W units free in front of it;
 * alpha31: the strip's alpha (the pause screen fades). */
void ge_portal_draw(const int32_t clip[3][4], const int32_t uv[3][2], int w, int h, int32_t d, int32_t reserve,
                    int alpha31) {
    /* the plane map from the three corners: X = a u + b v + c for X, Y, W */
    float u0 = uv[0][0] / 65536.0f, v0 = uv[0][1] / 65536.0f;
    float du1 = uv[1][0] / 65536.0f - u0, dv1 = uv[1][1] / 65536.0f - v0;
    float du2 = uv[2][0] / 65536.0f - u0, dv2 = uv[2][1] / 65536.0f - v0;
    float det = du1 * dv2 - du2 * dv1;
    if (det == 0.0f) return;
    for (int k = 0; k < 3; k++) {
        int kk = k == 2 ? 3 : k;
        float x0 = (float)clip[0][kk], dx1 = (float)clip[1][kk] - x0, dx2 = (float)clip[2][kk] - x0;
        float a = (dx1 * dv2 - dx2 * dv1) / det, b = (du1 * dx2 - du2 * dx1) / det;
        sM[k][0] = (int32_t)(a * 16.0f), sM[k][1] = (int32_t)(b * 16.0f), sM[k][2] = (int32_t)(x0 - a * u0 - b * v0);
    }
    /* the image's corners: one behind the eye (the Equipment page behind the camera, the Map page in front)
     * has no projection, emit would clamp it to giant triangles covering the screen in Link's colors */
    int64_t corner[4][3];
    map(0, 0, corner[0]), map(w << 16, 0, corner[1]), map(0, h << 16, corner[2]), map(w << 16, h << 16, corner[3]);
    for (int i = 0; i < 4; i++)
        if (corner[i][2] <= 0) return;
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    ge_gx1(GX_MTX_PUSH, 0);
    ge_gx1(GX_MTX_IDENTITY, 0);
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    ge_gx1(GX_MTX_PUSH, 0);
    /* the target's clear: black (Player_DrawPauseImpl's fill) */
    {
        int64_t (*p)[3] = corner;
        ge_gx1(GX_TEXIMAGE_PARAM, 0);
        ge_gx1(GX_POLYGON_ATTR, attr(GE_CULL_NONE, alpha31, 0));
        ge_gx1(GX_BEGIN_VTXS, GL_TRIANGLES);
        emit(p[0], d, 0, 0, 0, 0, 0), emit(p[2], d, 0, 0, 0, 0, 0), emit(p[1], d, 0, 0, 0, 0, 0);
        emit(p[1], d, 0, 0, 0, 0, 0), emit(p[2], d, 0, 0, 0, 0, 0), emit(p[3], d, 0, 0, 0, 0, 0);
    }
    int32_t span = sWmax - sWmin;
    if (span <= 0) span = 1;
    int32_t levels = reserve - 2;
    uint32_t tex = ~0u, pltt = ~0u, at = ~0u;
    for (int n = 0; n < sCount && levels > 0; n++) {
        const PTri *t = &sTri[n];
        int a = t->alpha < alpha31 ? t->alpha : alpha31;
        uint32_t f = attr(t->cull, a, t->equal);
        if (t->tex != tex) {
            tex = t->tex;
            ge_gx1(GX_TEXIMAGE_PARAM, tex);
            at = ~0u;
        }
        if (tex && t->pltt != pltt) pltt = t->pltt, ge_gx1(GX_PLTT_BASE, pltt), at = ~0u;
        if (f != at) {
            at = f;
            ge_gx1(GX_POLYGON_ATTR, f);
            ge_gx1(GX_BEGIN_VTXS, GL_TRIANGLES);
        }
        for (int i = 0; i < 3; i++) {
            const PVtx *v = &t->v[i];
            /* Link's screen position in the target, 16.16 texels */
            int32_t u = (int32_t)div64((int64_t)(v->x + v->w) * (w << 15), v->w);
            int32_t vv = (int32_t)div64((int64_t)(v->w - v->y) * (h << 15), v->w);
            int64_t p[3];
            map(u, vv, p);
            int32_t wd = d - reserve + 1 + (int32_t)div64((int64_t)(v->w - sWmin) * levels, span);
            emit(p, wd, v->r, v->g, v->b, v->s, v->t);
        }
    }
    ge_gx1(GX_MTX_POP, 1);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    ge_gx1(GX_MTX_POP, 1);
}
