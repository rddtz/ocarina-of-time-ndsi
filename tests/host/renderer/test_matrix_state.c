#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rsp_decode.h"
#include "rec_backend.h"
#include "mtx_helper.h"
#include "mtx_convert.h"

/* Segment 8 holds matrices (64 bytes each), segment 6 vertices, 9 viewport. */
static uint32_t sMtx[4][16];
static Vtx sVtx[3] = {
    {{{0, 0, 0}, 0, {0, 0}, {255, 255, 255, 255}}},
    {{{100, 0, 0}, 0, {0, 0}, {255, 255, 255, 255}}},
    {{{0, 100, 0}, 0, {0, 0}, {255, 255, 255, 255}}},
};
static Vp sVp = {{{640, 480, 511, 0}, {640, 480, 511, 0}}};

static RspState st;
static Rec rec;
static GeBackend be;

static void setup(void) {
    float m[4][4];
    rec_init(&rec, &be);
    rsp_init(&st, &be, rsp_resolve_simple);
    st.seg[6] = (uintptr_t)sVtx;
    st.seg[8] = (uintptr_t)sMtx;
    st.seg[9] = (uintptr_t)&sVp;
    identity(m); m[0][0] = 2.0f;  f2l(m, sMtx[0]);              /* A: scale x2 */
    identity(m); m[3][0] = 10.0f; f2l(m, sMtx[1]);              /* B: translate x+10 */
    identity(m); m[2][2] = -1.0f; m[2][3] = -1.0f; f2l(m, sMtx[2]); /* P: projection-like */
}

#define M(i) (0x08000000 + (i) * 64)
#define TRI gsSPVertex(0x06000000, 3, 0), gsSP1Triangle(0, 1, 2, 0)

static void expect_model(const int32_t unscaled[16]) {
    int32_t s[16];
    memcpy(s, unscaled, sizeof(s));
    mtx_scale_model(s);
    assert(memcmp(rec.model, s, sizeof(s)) == 0);
}

static void test_mtx_load_proj(void) {
    Gfx dl[] = {gsSPMatrix(M(2), G_MTX_PROJECTION | G_MTX_LOAD | G_MTX_NOPUSH), TRI, gsSPEndDisplayList()};
    int32_t p[16];
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    mtx_n64_to_ds(sMtx[2], p);
    assert(rec.proj_loads >= 1);
    assert(memcmp(rec.proj, p, sizeof(p)) == 0);
}

static void test_mtx_push_mul_pop(void) {
    Gfx dl[] = {gsSPMatrix(M(0), G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH), TRI,
                gsSPMatrix(M(1), G_MTX_MODELVIEW | G_MTX_MUL | G_MTX_PUSH), TRI,
                gsSPPopMatrix(G_MTX_MODELVIEW), TRI, gsSPEndDisplayList()};
    int32_t a[16], b[16], ba[16];
    setup();
    mtx_n64_to_ds(sMtx[0], a);
    mtx_n64_to_ds(sMtx[1], b);
    mtx_mul(b, a, ba); /* N64: new = M * current */
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.model_loads == 3);
    expect_model(a); /* after pop, back to A */
    setup();
    Gfx dl2[] = {gsSPMatrix(M(0), G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH),
                 gsSPMatrix(M(1), G_MTX_MODELVIEW | G_MTX_MUL | G_MTX_PUSH), TRI, gsSPEndDisplayList()};
    assert(rsp_run(&st, dl2) == RSP_OK);
    expect_model(ba);
    assert(ba[12] == 20 * 4096 && ba[0] == 8192); /* local translate, then parent scale */
}

static void test_model_sent_once(void) {
    Gfx dl[] = {gsSPMatrix(M(0), G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH), TRI, TRI, TRI,
                gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.tris == 3);
    assert(rec.model_loads == 1);
}

static void test_pop_empty(void) {
    Gfx dl[] = {gsSPPopMatrix(G_MTX_MODELVIEW), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(st.cnt.mtx_pop_empty == 1);
}

static void test_viewport(void) {
    Gfx dl[] = {gsSPViewport(0x09000000), TRI, gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.vp_calls == 1);
    assert(rec.vp[0] == 0 && rec.vp[1] == 0 && rec.vp[2] == 256 && rec.vp[3] == 192);
}

static void test_cull(void) {
    Gfx dl[] = {gsSPSetGeometryMode(G_CULL_BACK), TRI, gsSPClearGeometryMode(G_CULL_BACK),
                gsSPSetGeometryMode(G_CULL_FRONT), TRI, gsSPSetGeometryMode(G_CULL_BOTH), TRI,
                gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.tris == 2);
    assert(rec.cull == GE_CULL_FRONT);
    assert(rec.cull_calls == 2);
}

int main(void) {
    test_mtx_load_proj();
    test_mtx_push_mul_pop();
    test_model_sent_once();
    test_pop_empty();
    test_viewport();
    test_cull();
    printf("matrix_state: 6 passed\n");
    return 0;
}
