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
#define SEG_TEX 10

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
static Gfx sDl[256];

/* Test textures in N64 byte order (big endian), built once at run time. */
static struct {
    uint8_t rgba16[8 * 8 * 2];
    uint8_t ci4[16 * 16 / 2];
    uint8_t ia8[16 * 16];
    uint8_t i4[16 * 16 / 2];
    uint8_t ci8[16 * 16];
    uint8_t rgba32[8 * 8 * 4];
    uint8_t tlut16[16 * 2];
    uint8_t tlut256[256 * 2];
} __attribute__((aligned(8))) sTexData;
static int sTexReady;

static uint16_t c5551(int r, int g, int b, int a) {
    return (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a ? 1 : 0));
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void make_textures(void) {
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            int on = (x ^ y) & 1;
            put16(&sTexData.rgba16[(y * 8 + x) * 2], on ? c5551(255, 255, 255, 1) : c5551(200, 30, 30, 1));
            uint8_t *p = &sTexData.rgba32[(y * 8 + x) * 4];
            p[0] = (uint8_t)(x * 32), p[1] = (uint8_t)(y * 32), p[2] = 255, p[3] = 255;
        }
    for (int i = 0; i < 16; i++) put16(&sTexData.tlut16[i * 2], c5551(i * 16, 255 - i * 16, 64, 1));
    for (int i = 0; i < 256; i++) put16(&sTexData.tlut256[i * 2], c5551(255, i, (i * 4) & 255, 1));
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int k = y * 16 + x;
            int ci4 = ((x / 4) + (y / 4)) & 15; /* diagonal bands */
            sTexData.ci4[k / 2] |= (uint8_t)((k & 1) ? ci4 : ci4 << 4);
            sTexData.ia8[k] = (uint8_t)((x << 4) | 15);  /* intensity ramp, opaque */
            int i4 = ((x - 8) * (x - 8) + (y - 8) * (y - 8)) / 8; /* rings */
            i4 = 15 - (i4 & 15);
            sTexData.i4[k / 2] |= (uint8_t)((k & 1) ? i4 : i4 << 4);
            sTexData.ci8[k] = (uint8_t)(y * 16);
        }
    /* tc per face corner in s10.5, two repeats across the face */
    static const int sz[6] = {8, 16, 16, 16, 16, 8};
    for (int f = 0; f < 6; f++) {
        int w = 2 * sz[f] << 5;
        static const int u[4] = {0, 1, 1, 0}, v[4] = {1, 1, 0, 0};
        for (int k = 0; k < 4; k++) {
            sCube[f * 4 + k].v.tc[0] = (short)(u[k] * w);
            sCube[f * 4 + k].v.tc[1] = (short)(v[k] * w);
        }
    }
    sTexReady = 1;
}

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

    if (!sTexReady) make_textures();

    Gfx *g = sDl;
    gSPSegment(g++, SEG_VTX, (uintptr_t)sCube);
    gSPSegment(g++, SEG_TEX, (uintptr_t)&sTexData);
    gSPSegment(g++, SEG_MTX, (uintptr_t)sMtx);
    gSPSegment(g++, SEG_MISC, (uintptr_t)&sMisc);
    gSPViewport(g++, SEGADDR(SEG_MISC, &sMisc.vp, &sMisc));
    gSPMatrix(g++, SEGADDR(SEG_MTX, &sMtx[0], sMtx), G_MTX_PROJECTION | G_MTX_LOAD | G_MTX_NOPUSH);
    gSPMatrix(g++, SEGADDR(SEG_MTX, &sMtx[1], sMtx), G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
    gSPNumLights(g++, NUMLIGHTS_1);
    gSPLight(g++, SEGADDR(SEG_MISC, &sMisc.dir, &sMisc), 1);
    gSPLight(g++, SEGADDR(SEG_MISC, &sMisc.amb, &sMisc), 2);
    gSPLoadGeometryMode(g++, G_SHADE | G_LIGHTING | G_CULL_BACK);
    gDPPipeSync(g++);
    gDPSetCycleType(g++, G_CYC_1CYCLE);
    gDPSetCombineMode(g++, G_CC_MODULATEIDECALA, G_CC_MODULATEIDECALA);
    gSPTexture(g++, 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);
    gSPVertex(g++, SEGADDR(SEG_VTX, sCube, sCube), 24, 0);
#define TEX(p) SEGADDR(SEG_TEX, sTexData.p, &sTexData)
    for (int f = 0; f < 6; f++) {
        gDPPipeSync(g++);
        gDPSetTextureLUT(g++, (f == 1 || f == 4) ? G_TT_RGBA16 : G_TT_NONE);
        switch (f) {
            case 0:
                gDPLoadTextureBlock(g++, TEX(rgba16), G_IM_FMT_RGBA, G_IM_SIZ_16b, 8, 8, 0, G_TX_WRAP, G_TX_WRAP, 3, 3, 0, 0);
                break;
            case 1:
                gDPLoadTLUT_pal16(g++, 0, TEX(tlut16));
                gDPLoadTextureBlock_4b(g++, TEX(ci4), G_IM_FMT_CI, 16, 16, 0, G_TX_WRAP, G_TX_WRAP, 4, 4, 0, 0);
                break;
            case 2:
                gDPLoadTextureBlock(g++, TEX(ia8), G_IM_FMT_IA, G_IM_SIZ_8b, 16, 16, 0, G_TX_WRAP, G_TX_WRAP, 4, 4, 0, 0);
                break;
            case 3:
                gDPLoadTextureBlock_4b(g++, TEX(i4), G_IM_FMT_I, 16, 16, 0, G_TX_WRAP, G_TX_WRAP, 4, 4, 0, 0);
                break;
            case 4:
                gDPLoadTLUT_pal256(g++, TEX(tlut256));
                gDPLoadTextureBlock(g++, TEX(ci8), G_IM_FMT_CI, G_IM_SIZ_8b, 16, 16, 0, G_TX_WRAP, G_TX_WRAP, 4, 4, 0, 0);
                break;
            default:
                gDPLoadTextureBlock(g++, TEX(rgba32), G_IM_FMT_RGBA, G_IM_SIZ_32b, 8, 8, 0, G_TX_WRAP, G_TX_WRAP, 3, 3, 0, 0);
                break;
        }
        int b = f * 4;
        gSP2Triangles(g++, b, b + 1, b + 2, 0, b, b + 2, b + 3, 0);
    }
    /* 2D: a 32x32 copy-mode texture rect top left, a red fill bar at the bottom */
    gDPPipeSync(g++);
    gDPSetCycleType(g++, G_CYC_COPY);
    gDPSetTextureLUT(g++, G_TT_NONE);
    gDPLoadTextureBlock(g++, TEX(rgba16), G_IM_FMT_RGBA, G_IM_SIZ_16b, 8, 8, 0, G_TX_WRAP, G_TX_WRAP, 3, 3, 0, 0);
    gSPTextureRectangle(g++, 8 << 2, 8 << 2, 39 << 2, 39 << 2, G_TX_RENDERTILE, 0, 0, 2 << 10, 1 << 9);
    gDPPipeSync(g++);
    gDPSetCycleType(g++, G_CYC_FILL);
    gDPSetFillColor(g++, 0xF801F801);
    gDPFillRectangle(g++, 110, 226, 209, 233);
    gSPEndDisplayList(g++);
    return sDl;
}
