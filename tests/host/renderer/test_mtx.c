#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "mtx_convert.h"
#include "mtx_helper.h"

static void test_mtx_identity(void) {
    float mf[4][4];
    uint32_t w[16];
    int32_t o[16], g[16];
    identity(mf);
    f2l(mf, w);
    mtx_n64_read(w, o);
    for (int i = 0; i < 16; i++) assert(o[i] == ((i % 5 == 0) ? 65536 : 0));
    mtx_ge_proj(o, g);
    for (int i = 0; i < 16; i++) assert(g[i] == ((i % 5 == 0) ? 4096 : 0));
}

static void test_mtx_values(void) {
    float mf[4][4];
    uint32_t w[16];
    int32_t o[16], g[16];
    identity(mf);
    mf[0][0] = 1.5f;
    mf[1][2] = -2.25f;
    mf[3][0] = 100.0f;
    mf[3][1] = -0.5f;
    f2l(mf, w);
    mtx_n64_read(w, o);
    assert(o[0] == 98304 && o[6] == -147456 && o[12] == 6553600 && o[13] == -32768);
    mtx_ge_proj(o, g);
    assert(g[0] == 6144 && g[6] == -9216 && g[12] == 409600 && g[13] == -2048);
}

/* OoT actors are scaled by 0.01: the GE value must keep that within 0.1%. */
static void test_mtx_actor_scale(void) {
    float mf[4][4];
    uint32_t w[16];
    int32_t o[16], g[16];
    identity(mf);
    mf[0][0] = mf[1][1] = mf[2][2] = 0.01f;
    f2l(mf, w);
    mtx_n64_read(w, o);
    mtx_ge_model(o, g);
    int32_t exact = 167772; /* 0.01 * 4096 * 4096 */
    assert(abs(g[0] - exact) * 1000 <= exact);
}

static void test_mtx_extremes(void) {
    float mf[4][4];
    uint32_t w[16];
    int32_t o[16], g[16];
    identity(mf);
    mf[0][0] = 2000.0f;
    mf[1][1] = -2000.0f;
    mf[3][0] = 32767.0f;
    f2l(mf, w);
    mtx_n64_read(w, o);
    mtx_ge_model(o, g);
    assert(g[0] == INT32_MAX);
    assert(g[5] == INT32_MIN);
    assert(g[10] == 4096 * 4096);
    assert(g[12] == 32767 * 4096); /* translation row is not scaled */
}

static void test_mtx_mul(void) {
    int32_t a[16] = {0}, b[16] = {0}, o[16];
    for (int i = 0; i < 4; i++) a[i * 5] = b[i * 5] = 65536;
    a[0] = 2 * 65536;    /* scale x by 2 */
    b[12] = 10 * 65536;  /* translate x by 10 */
    mtx_mul(a, b, o);
    assert(o[0] == 2 * 65536 && o[12] == 10 * 65536);
    mtx_mul(b, a, o);    /* translate then scale: translation doubles */
    assert(o[12] == 20 * 65536);
    a[0] = INT32_MAX;
    b[0] = 4 * 65536;
    mtx_mul(a, b, o);
    assert(o[0] == INT32_MAX); /* saturates, no wrap */
}

int main(void) {
    test_mtx_identity();
    test_mtx_values();
    test_mtx_actor_scale();
    test_mtx_extremes();
    test_mtx_mul();
    printf("mtx: 5 passed\n");
    return 0;
}
