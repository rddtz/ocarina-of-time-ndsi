#include "rsp_light.h"

static uint32_t isqrt64(uint64_t v) {
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

void light_prepare(const RspLights *l, const int32_t mv[16], int32_t coeff[RSP_LIGHTS_MAX][3]) {
    for (int i = 0; i < l->count; i++) {
        const int8_t *d = l->slot[i].dir;
        int64_t c[3];
        for (int j = 0; j < 3; j++) {
            c[j] = (int64_t)d[0] * mv[j * 4 + 0] + (int64_t)d[1] * mv[j * 4 + 1] + (int64_t)d[2] * mv[j * 4 + 2];
        }
        /* Bring |c| under 2^30 so the squared length fits in int64. */
        int64_t big = 0;
        for (int j = 0; j < 3; j++) {
            int64_t a = c[j] < 0 ? -c[j] : c[j];
            if (a > big) big = a;
        }
        while (big >= ((int64_t)1 << 30)) {
            for (int j = 0; j < 3; j++) c[j] >>= 1;
            big >>= 1;
        }
        uint32_t len = isqrt64((uint64_t)(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
        for (int j = 0; j < 3; j++) coeff[i][j] = len ? (int32_t)(c[j] * 4096 / (int64_t)len) : 0;
    }
}

void light_vertex(const RspLights *l, const int32_t coeff[RSP_LIGHTS_MAX][3], int8_t nx, int8_t ny, int8_t nz,
                  uint8_t out_rgb[3]) {
    const uint8_t *amb = l->slot[l->count].col;
    int32_t rgb[3] = {amb[0], amb[1], amb[2]};
    for (int i = 0; i < l->count; i++) {
        /* / 127 without a divide (the ARM9 has none): * 516 >> 16, |dot| <= 3 * 127 * 4096 keeps it in 32 bits */
        int32_t in = ((nx * coeff[i][0] + ny * coeff[i][1] + nz * coeff[i][2]) * 516) >> 16; /* Q12 */
        if (in <= 0) continue;
        for (int k = 0; k < 3; k++) rgb[k] += (in * l->slot[i].col[k]) >> 12;
    }
    for (int k = 0; k < 3; k++) out_rgb[k] = (uint8_t)(rgb[k] > 255 ? 255 : rgb[k]);
}
