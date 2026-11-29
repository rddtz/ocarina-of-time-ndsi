/*
 * Synthetic scene built with the game's own gbi.h macros, so the decoder
 * sees display lists shaped like the ones OoT emits. gbi side only: no nds.h.
 */
#include <math.h>
#include <stdint.h>
#include "n64_gbi.h"
#include "scene.h"

#define SEG_VTX 6
#define SEG_MTX 8
#define SEG_MISC 9

/* 24 vertices, 4 per face, normal in cn[0..2] (lighting on). */
#define V(x, y, z, nx, ny, nz) {{{x, y, z}, 0, {0, 0}, {(u8)(nx), (u8)(ny), (u8)(nz), 255}}}
static Vtx sCube[24] = {
    V(-100, -100, 100, 0, 0, 127), V(100, -100, 100, 0, 0, 127), V(100, 100, 100, 0, 0, 127), V(-100, 100, 100, 0, 0, 127),
    V(100, -100, -100, 0, 0, -127), V(-100, -100, -100, 0, 0, -127), V(-100, 100, -100, 0, 0, -127), V(100, 100, -100, 0, 0, -127),
    V(100, -100, 100, 127, 0, 0), V(100, -100, -100, 127, 0, 0), V(100, 100, -100, 127, 0, 0), V(100, 100, 100, 127, 0, 0),
    V(-100, -100, -100, -127, 0, 0), V(-100, -100, 100, -127, 0, 0), V(-100, 100, 100, -127, 0, 0), V(-100, 100, -100, -127, 0, 0),
    V(-100, 100, 100, 0, 127, 0), V(100, 100, 100, 0, 127, 0), V(100, 100, -100, 0, 127, 0), V(-100, 100, -100, 0, 127, 0),
    V(-100, -100, -100, 0, -127, 0), V(100, -100, -100, 0, -127, 0), V(100, -100, 100, 0, -127, 0), V(-100, -100, 100, 0, -127, 0),
};

/* Matrices and lights live in segments; all addresses below are segmented. */
static Mtx sMtx[2]; /* 0: projection, 1: model */
static struct {
    Vp vp;
    Light_t dir;
    Light_t amb;
} sMisc = {
    {{{640, 480, 511, 0}, {640, 480, 511, 0}}},
    {{255, 240, 220}, 0, {255, 240, 220}, 0, {60, 70, 90}, 0},
    {{90, 70, 50}, 0, {90, 70, 50}, 0, {0, 0, 0}, 0},
};
static Gfx sDl[64];

/* guMtxF2L layout with 32-bit words. */
static void f2l(float mf[4][4], Mtx *m) {
    uint32_t *ai = (uint32_t *)m, *af = ai + 8;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 2; j++) {
            int32_t e1 = (int32_t)(mf[i][j * 2] * 65536.0f);
            int32_t e2 = (int32_t)(mf[i][j * 2 + 1] * 65536.0f);
            *(ai++) = ((uint32_t)e1 & 0xFFFF0000u) | (((uint32_t)e2 >> 16) & 0xFFFFu);
            *(af++) = (((uint32_t)e1 << 16) & 0xFFFF0000u) | ((uint32_t)e2 & 0xFFFFu);
        }
    }
}

static void perspective(float m[4][4], float fovy_deg, float aspect, float n, float f) {
    float t = 1.0f / tanf(fovy_deg * 3.14159265f / 360.0f);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) m[i][j] = 0.0f;
    m[0][0] = t / aspect;
    m[1][1] = t;
    m[2][2] = (n + f) / (n - f);
    m[2][3] = -1.0f;
    m[3][2] = 2.0f * n * f / (n - f);
}

/* Row-vector order: rotate about Y, then X, then move away from the camera. */
static void model(float m[4][4], float a) {
    float cy = cosf(a), sy = sinf(a), cx = cosf(a * 0.5f), sx = sinf(a * 0.5f);
    float r[4][4] = {
        {cy, sy * sx, -sy * cx, 0},
        {0, cx, sx, 0},
        {sy, -cy * sx, cy * cx, 0},
        {0, 0, -450.0f, 1},
    };
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) m[i][j] = r[i][j];
}

/* Float reference for vertex i: clip coords as 20.12 raw (GE units). */
void scene_expect(float angle, int i, int16_t pos[3], int32_t clip[4]) {
    float mm[4][4], pm[4][4], w[4], c[4];
    model(mm, angle);
    perspective(pm, 60.0f, 4.0f / 3.0f, 10.0f, 2000.0f);
    float v[4] = {sCube[i].v.ob[0], sCube[i].v.ob[1], sCube[i].v.ob[2], 1.0f};
    for (int j = 0; j < 4; j++) {
        w[j] = 0.0f;
        for (int k = 0; k < 4; k++) w[j] += v[k] * mm[k][j];
    }
    for (int j = 0; j < 4; j++) {
        c[j] = 0.0f;
        for (int k = 0; k < 4; k++) c[j] += w[k] * pm[k][j];
        clip[j] = (int32_t)(c[j] * 4096.0f);
    }
    for (int j = 0; j < 3; j++) pos[j] = sCube[i].v.ob[j];
}

#define SEGADDR(seg, ptr, base) (((seg) << 24) | (uint32_t)((uintptr_t)(ptr) - (uintptr_t)(base)))

Gfx *scene_build(float angle) {
    float m[4][4];
    perspective(m, 60.0f, 4.0f / 3.0f, 10.0f, 2000.0f);
    f2l(m, &sMtx[0]);
    model(m, angle);
    f2l(m, &sMtx[1]);

    Gfx *g = sDl;
    gSPSegment(g++, SEG_VTX, (uintptr_t)sCube);
    gSPSegment(g++, SEG_MTX, (uintptr_t)sMtx);
    gSPSegment(g++, SEG_MISC, (uintptr_t)&sMisc);
    gSPViewport(g++, SEGADDR(SEG_MISC, &sMisc.vp, &sMisc));
    gSPMatrix(g++, SEGADDR(SEG_MTX, &sMtx[0], sMtx), G_MTX_PROJECTION | G_MTX_LOAD | G_MTX_NOPUSH);
    gSPMatrix(g++, SEGADDR(SEG_MTX, &sMtx[1], sMtx), G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
    gSPNumLights(g++, NUMLIGHTS_1);
    gSPLight(g++, SEGADDR(SEG_MISC, &sMisc.dir, &sMisc), 1);
    gSPLight(g++, SEGADDR(SEG_MISC, &sMisc.amb, &sMisc), 2);
    gSPLoadGeometryMode(g++, G_SHADE | G_LIGHTING | G_CULL_BACK);
    gSPVertex(g++, SEGADDR(SEG_VTX, sCube, sCube), 24, 0);
    for (int f = 0; f < 6; f++) {
        int b = f * 4;
        gSP2Triangles(g++, b, b + 1, b + 2, 0, b, b + 2, b + 3, 0);
    }
    gSPEndDisplayList(g++);
    return sDl;
}
