#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "mtx_convert.h"

/* 32-bit port of guMtxF2L (game/src/libultra/gu/mtxutil.c) used as oracle. */
static void f2l(float mf[4][4], uint32_t w[16]) {
    uint32_t *ai = &w[0], *af = &w[8];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 2; j++) {
            int32_t e1 = (int32_t)(mf[i][j * 2] * 65536.0f);
            int32_t e2 = (int32_t)(mf[i][j * 2 + 1] * 65536.0f);
            *(ai++) = ((uint32_t)e1 & 0xFFFF0000u) | (((uint32_t)e2 >> 16) & 0xFFFFu);
            *(af++) = (((uint32_t)e1 << 16) & 0xFFFF0000u) | ((uint32_t)e2 & 0xFFFFu);
        }
    }
}

static void identity(float m[4][4]) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) m[i][j] = (i == j) ? 1.0f : 0.0f;
}

static void test_mtx_identity(void) {
    float mf[4][4];
    uint32_t w[16];
    int32_t o[16];
    identity(mf);
    f2l(mf, w);
    mtx_n64_to_ds(w, o);
    for (int i = 0; i < 16; i++) assert(o[i] == ((i % 5 == 0) ? 4096 : 0));
}

static void test_mtx_values(void) {
    float mf[4][4];
    uint32_t w[16];
    int32_t o[16];
    identity(mf);
    mf[0][0] = 1.5f;
    mf[1][2] = -2.25f;
    mf[3][0] = 100.0f;
    mf[3][1] = -0.5f;
    f2l(mf, w);
    mtx_n64_to_ds(w, o);
    assert(o[0] == 6144);
    assert(o[6] == -9216);
    assert(o[12] == 409600);
    assert(o[13] == -2048);
}

static void test_mtx_extremes(void) {
    float mf[4][4];
    uint32_t w[16];
    int32_t o[16];
    identity(mf);
    mf[0][0] = 2000.0f;
    mf[1][1] = -2000.0f;
    mf[3][0] = 32767.0f;
    f2l(mf, w);
    mtx_n64_to_ds(w, o);
    mtx_scale_model(o);
    assert(o[0] == INT32_MAX);
    assert(o[5] == INT32_MIN);
    assert(o[10] == 4096 * 4096);
    assert(o[12] == 32767 * 4096); /* translation row is not scaled */
}

static void test_mtx_mul(void) {
    int32_t a[16] = {0}, b[16] = {0}, o[16];
    for (int i = 0; i < 4; i++) a[i * 5] = b[i * 5] = 4096;
    a[0] = 8192;        /* scale x by 2 */
    b[12] = 10 * 4096;  /* then translate x by 10 */
    mtx_mul(a, b, o);
    assert(o[0] == 8192);
    assert(o[12] == 10 * 4096);
    mtx_mul(b, a, o);   /* translate then scale: translation doubles */
    assert(o[12] == 20 * 4096);
}

int main(void) {
    test_mtx_identity();
    test_mtx_values();
    test_mtx_extremes();
    test_mtx_mul();
    printf("mtx: 4 passed\n");
    return 0;
}
