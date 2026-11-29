#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rsp_decode.h"
#include "rec_backend.h"

static Vtx sVtx[3] = {
    {{{-10, 0, 5}, 0, {32, 64}, {255, 0, 0, 255}}},
    {{{10, 0, 5}, 0, {96, 64}, {0, 255, 0, 255}}},
    {{{0, 20, 5}, 0, {64, 0}, {0, 0, 255, 128}}},
};

static RspState st;
static Rec rec;
static GeBackend be;

static void setup(void) {
    rec_init(&rec, &be);
    rsp_init(&st, &be, rsp_resolve_simple);
    st.seg[6] = (uintptr_t)sVtx;
}

static void test_tri1(void) {
    Gfx dl[] = {gsSPVertex(0x06000000, 3, 0), gsSP1Triangle(0, 1, 2, 0), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.tris == 1);
    assert(rec.tri[0][0].x == -10 && rec.tri[0][0].z == 5);
    assert(rec.tri[0][1].s == 96 && rec.tri[0][1].t == 64);
    assert(rec.tri[0][2].b == 255 && rec.tri[0][2].a == 128);
}

static void test_tri2_quad(void) {
    Gfx dl[] = {gsSPVertex(0x06000000, 3, 0), gsSP2Triangles(0, 1, 2, 0, 2, 1, 0, 0),
                gsSP1Quadrangle(0, 1, 2, 0, 0), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.tris == 4);
}

static void test_vtx_offset(void) {
    Gfx dl[] = {gsSPVertex(0x06000000, 2, 30), gsSP1Triangle(30, 31, 30, 0), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(st.vtx[30].v.x == -10 && st.vtx[31].v.x == 10);
    assert(rec.tris == 1);
}

static Gfx sSub[] = {gsSP1Triangle(0, 1, 2, 0), gsSPEndDisplayList()};

static void test_dl_call_branch(void) {
    Gfx call[] = {gsSPVertex(0x06000000, 3, 0), gsSPDisplayList(0x07000000), gsSP1Triangle(0, 1, 2, 0),
                  gsSPEndDisplayList()};
    Gfx branch[] = {gsSPVertex(0x06000000, 3, 0), gsSPBranchList(0x07000000), gsSP1Triangle(0, 1, 2, 0),
                    gsSPEndDisplayList()};
    setup();
    st.seg[7] = (uintptr_t)sSub;
    assert(rsp_run(&st, call) == RSP_OK);
    assert(rec.tris == 2);
    setup();
    st.seg[7] = (uintptr_t)sSub;
    assert(rsp_run(&st, branch) == RSP_OK);
    assert(rec.tris == 1);
}

static Gfx sSelf[] = {gsSPDisplayList(0x07000000), gsSPEndDisplayList()};

static void test_dl_depth(void) {
    setup();
    st.seg[7] = (uintptr_t)sSelf;
    assert(rsp_run(&st, sSelf) == RSP_ERR_DEPTH);
}

static void test_segment_moveword(void) {
    Gfx dl[] = {gsSPSegment(6, 0), gsSPVertex(0x06000000, 3, 0), gsSP1Triangle(0, 1, 2, 0),
                gsSPSegment(9, 0x1234), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(st.seg[6] == 0);
    assert(st.seg[9] == 0x1234);
    assert(st.cnt.bad_addr == 1);
}

static void test_tri_oob(void) {
    Gfx dl[] = {gsSPVertex(0x06000000, 3, 0), gsSP1Triangle(0, 1, 64, 0), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(rec.tris == 0);
    assert(st.cnt.tris_oob == 1);
}

static void test_unset_segment(void) {
    Gfx dl[] = {gsSPVertex(0x0B000000, 3, 0), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(st.cnt.bad_addr == 1);
}

static Gfx sLoop[] = {gsSPBranchList(0x07000000)};

static void test_branch_loop(void) {
    setup();
    st.seg[7] = (uintptr_t)sLoop;
    assert(rsp_run(&st, sLoop) == RSP_ERR_LOOP);
}

static void test_unknown_op(void) {
    Gfx dl[] = {{{0x55000000u, 0}}, {{0x55000000u, 0}}, gsDPPipeSync(), gsSPEndDisplayList()};
    setup();
    assert(rsp_run(&st, dl) == RSP_OK);
    assert(st.cnt.unknown_ops == 2);
    assert(st.cnt.unknown_seen[0x55 >> 3] & (1 << (0x55 & 7)));
}

int main(void) {
    test_tri1();
    test_tri2_quad();
    test_vtx_offset();
    test_dl_call_branch();
    test_dl_depth();
    test_segment_moveword();
    test_tri_oob();
    test_unset_segment();
    test_unknown_op();
    test_branch_loop();
    printf("decode: 10 passed\n");
    return 0;
}
