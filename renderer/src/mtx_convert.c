#include "mtx_convert.h"

static int32_t sat32(int64_t v) {
    if (v > INT32_MAX) return INT32_MAX;
    if (v < INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}

void mtx_n64_read(const uint32_t words[16], int32_t out[16]) {
    for (int i = 0; i < 4; i++) {
        for (int c = 0; c < 4; c++) {
            int k = i * 2 + c / 2;
            int shift = (c & 1) ? 0 : 16;
            uint32_t ip = (words[k] >> shift) & 0xFFFFu;
            uint32_t fp = (words[8 + k] >> shift) & 0xFFFFu;
            out[i * 4 + c] = (int32_t)((ip << 16) | fp);
        }
    }
}

void mtx_mul(const int32_t a[16], const int32_t b[16], int32_t out[16]) {
    int32_t r[16];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            int64_t acc = 0;
            for (int k = 0; k < 4; k++) acc += ((int64_t)a[i * 4 + k] * b[k * 4 + j]) >> 16;
            r[i * 4 + j] = sat32(acc);
        }
    }
    for (int i = 0; i < 16; i++) out[i] = r[i];
}

void mtx_ge_model(const int32_t m[16], int32_t out[16]) {
    for (int i = 0; i < 12; i++) out[i] = sat32((int64_t)m[i] << (MTX_GE_VTX_SHIFT - MTX_GE_CLIP_SHIFT - 4));
    for (int i = 12; i < 16; i++) out[i] = (m[i] + (1 << (MTX_GE_CLIP_SHIFT + 3))) >> (MTX_GE_CLIP_SHIFT + 4);
}

void mtx_ge_proj(const int32_t m[16], int32_t out[16]) {
    for (int i = 0; i < 16; i++) out[i] = m[i] >> 4;
}
