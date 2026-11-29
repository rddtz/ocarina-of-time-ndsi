/*
 * GeBackend for the DS geometry engine. Vertices arrive as raw N64 s16 and
 * are sent as v16; the model matrix already carries the 4096 scale.
 * This file sees libnds only, never gbi.h (their u32 typedefs differ).
 */
#include <nds.h>
#include "ge_nds.h"

static int sCull = GE_CULL_NONE, sAlpha = 31;

static u32 poly_fmt(int mode, int alpha) {
    u32 cull = mode == GE_CULL_BACK ? POLY_CULL_BACK : mode == GE_CULL_FRONT ? POLY_CULL_FRONT : POLY_CULL_NONE;
    return POLY_ALPHA(alpha) | cull;
}

static void load4x4(const int32_t m[16]) {
    for (int i = 0; i < 16; i++) MATRIX_LOAD4x4 = m[i];
}

static void begin_frame(void *ctx) {
    (void)ctx;
    glPolyFmt(poly_fmt(sCull, sAlpha));
    glBegin(GL_TRIANGLES);
}

static void end_frame(void *ctx) {
    (void)ctx;
    glEnd();
    glFlush(0);
}

static void set_viewport(void *ctx, int x, int y, int w, int h) {
    (void)ctx;
    if (w <= 0 || h <= 0) return;
    /* DS viewport is (x1, y1, x2, y2) with y counted from the bottom. */
    glViewport(x, 192 - (y + h), x + w - 1, 191 - y);
}

static void load_projection(void *ctx, const int32_t m[16]) {
    (void)ctx;
    MATRIX_CONTROL = GL_PROJECTION;
    load4x4(m);
    MATRIX_CONTROL = GL_MODELVIEW;
}

static void load_modelview(void *ctx, const int32_t m[16]) {
    (void)ctx;
    MATRIX_CONTROL = GL_MODELVIEW;
    load4x4(m);
}

static void set_poly(void *ctx, int cull, int alpha31) {
    (void)ctx;
    sCull = cull;
    sAlpha = alpha31;
    /* Polygon attributes latch on the next BEGIN_VTXS. */
    glPolyFmt(poly_fmt(sCull, sAlpha));
    glBegin(GL_TRIANGLES);
}

static inline void vertex(const GeVtx *v) {
    glColor3b(v->r, v->g, v->b);
    glVertex3v16(v->x, v->y, v->z);
}

static void triangle(void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    (void)ctx;
    vertex(a);
    vertex(b);
    vertex(c);
}

static const GeBackend sBackend = {
    .ctx = 0,
    .begin_frame = begin_frame,
    .end_frame = end_frame,
    .set_viewport = set_viewport,
    .load_projection = load_projection,
    .load_modelview = load_modelview,
    .set_poly = set_poly,
    .triangle = triangle,
};

const GeBackend *ge_nds_backend(void) {
    return &sBackend;
}
