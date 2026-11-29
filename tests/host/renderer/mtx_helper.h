#ifndef MTX_HELPER_H
#define MTX_HELPER_H

#include <stdint.h>

/* 32-bit port of guMtxF2L (game/src/libultra/gu/mtxutil.c) used as oracle. */
static inline void f2l(float mf[4][4], uint32_t w[16]) {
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

static inline void identity(float m[4][4]) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) m[i][j] = (i == j) ? 1.0f : 0.0f;
}

#endif
