#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rsp_light.h"
#include "rec_backend.h"

static int32_t sIdent[16];

static void ident(void) {
    for (int i = 0; i < 16; i++) sIdent[i] = (i % 5 == 0) ? 65536 : 0;
}

static RspLights one_light(void) {
    RspLights l;
    memset(&l, 0, sizeof(l));
    l.count = 1;
    l.slot[0] = (RspLight){{255, 255, 255}, {0, 0, 127}};
    l.slot[1] = (RspLight){{32, 32, 32}, {0, 0, 0}};
    return l;
}

static void lit(const RspLights *l, const int32_t mv[16], int nx, int ny, int nz, uint8_t out[3]) {
    int32_t c[RSP_LIGHTS_MAX][3];
    light_prepare(l, mv, c);
    light_vertex(l, c, (int8_t)nx, (int8_t)ny, (int8_t)nz, out);
}

static void test_basic(void) {
    RspLights l = one_light();
    uint8_t o[3];
    ident();
    lit(&l, sIdent, 0, 0, 127, o);
    assert(o[0] == 255 && o[1] == 255 && o[2] == 255);
    lit(&l, sIdent, 0, 0, -127, o);
    assert(o[0] == 32);
    lit(&l, sIdent, 127, 0, 0, o);
    assert(o[0] == 32);
}

/* Float reference with the gfx_pc.c formula. */
static int ref(const RspLights *l, const float m[4][4], int nx, int ny, int nz) {
    float r = l->slot[l->count].col[0];
    for (int i = 0; i < l->count; i++) {
        float d[3] = {l->slot[i].dir[0] / 127.0f, l->slot[i].dir[1] / 127.0f, l->slot[i].dir[2] / 127.0f};
        float c[3];
        for (int j = 0; j < 3; j++) c[j] = d[0] * m[j][0] + d[1] * m[j][1] + d[2] * m[j][2];
        float len = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        for (int j = 0; j < 3; j++) c[j] /= len;
        float in = (nx * c[0] + ny * c[1] + nz * c[2]) / 127.0f;
        if (in > 0) r += in * l->slot[i].col[0];
    }
    return r > 255 ? 255 : (int)r;
}

static void test_rotation(void) {
    RspLights l = one_light();
    l.slot[0].col[0] = l.slot[0].col[1] = l.slot[0].col[2] = 150;
    l.slot[0].dir[0] = 90, l.slot[0].dir[2] = 90; /* not unit length on purpose */
    float a = 0.6f, m[4][4] = {{cosf(a), 0, -sinf(a), 0}, {0, 1, 0, 0}, {sinf(a), 0, cosf(a), 0}, {0, 0, 0, 1}};
    int32_t mv[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) mv[i * 4 + j] = (int32_t)lroundf(m[i][j] * 65536.0f);
    int normals[4][3] = {{127, 0, 0}, {0, 0, 127}, {90, 0, 90}, {-50, 60, 90}};
    for (int k = 0; k < 4; k++) {
        uint8_t o[3];
        lit(&l, mv, normals[k][0], normals[k][1], normals[k][2], o);
        int e = ref(&l, m, normals[k][0], normals[k][1], normals[k][2]);
        assert(abs(o[0] - e) <= 2);
    }
}

static void test_seven_saturate(void) {
    RspLights l;
    memset(&l, 0, sizeof(l));
    l.count = 7;
    for (int i = 0; i < 7; i++) l.slot[i] = (RspLight){{60, 10, 0}, {0, 0, 127}};
    uint8_t o[3];
    ident();
    lit(&l, sIdent, 0, 0, 127, o);
    assert(o[0] == 255);
    assert(o[1] >= 69 && o[1] <= 70);
    assert(o[2] == 0);
}

/* Decoder path: G_LIGHTING on uses lights, off passes the vertex color. */
static Vtx sVtx[3] = {
    {{{0, 0, 0}, 0, {0, 0}, {0, 0, 127, 255}}},
    {{{9, 0, 0}, 0, {0, 0}, {0, 0, 127, 255}}},
    {{{0, 9, 0}, 0, {0, 0}, {0, 0, 127, 255}}},
};
static Light_t sDir = {{100, 0, 0}, 0, {100, 0, 0}, 0, {0, 0, 127}, 0};
static Light_t sAmb = {{20, 20, 20}, 0, {20, 20, 20}, 0, {0, 0, 0}, 0};

static void test_decoder_lighting(void) {
    RspState st;
    Rec rec;
    GeBackend be;
    Gfx dl[] = {gsSPNumLights(NUMLIGHTS_1), gsSPLight(0x0A000000, 1), gsSPLight(0x0B000000, 2),
                gsSPSetGeometryMode(G_LIGHTING), gsSPVertex(0x06000000, 3, 0), gsSP1Triangle(0, 1, 2, 0),
                gsSPClearGeometryMode(G_LIGHTING), gsSPVertex(0x06000000, 3, 0), gsSP1Triangle(0, 1, 2, 0),
                gsSPEndDisplayList()};
    rec_init(&rec, &be);
    rsp_init(&st, &be, rsp_resolve_simple);
    st.seg[6] = (uintptr_t)sVtx;
    st.seg[0xA] = (uintptr_t)&sDir;
    st.seg[0xB] = (uintptr_t)&sAmb;
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.tris == 2);
    assert(rec.tri[0][0].r == 120 && rec.tri[0][0].g == 20 && rec.tri[0][0].a == 255);
    assert(rec.tri[1][0].r == 0 && rec.tri[1][0].b == 127);
}

/* Saturated model matrices must not wrap the light math. */
static void test_huge_model(void) {
    RspLights l = one_light();
    int32_t mv[16] = {0};
    mv[0] = mv[5] = mv[10] = INT32_MAX;
    mv[15] = 65536;
    uint8_t o[3];
    lit(&l, mv, 0, 0, 127, o);
    assert(o[0] == 255);
    lit(&l, mv, 0, 0, -127, o);
    assert(o[0] == 32);
}

int main(void) {
    test_huge_model();
    test_basic();
    test_rotation();
    test_seven_saturate();
    test_decoder_lighting();
    printf("light: 5 passed\n");
    return 0;
}
