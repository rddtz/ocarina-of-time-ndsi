#include "rsp_light.h"

static uint32_t isqrt32(uint32_t v) {
    uint32_t r = 0, bit = 1u << 30;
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
    return r;
}

/* Called for every lit matrix: the direction is brought to 15 bits so that its length and the normalization
 * need 32-bit arithmetic only, one division per light (the ARM9 has no divide instruction; 64-bit divisions
 * were library calls of hundreds of cycles). Within one unit of Q12 of the exact result. */
void light_prepare(const RspLights *l, const int32_t mv[16], int32_t coeff[RSP_LIGHTS_MAX][3]) {
    for (int i = 0; i < l->count; i++) {
        const int8_t *d = l->slot[i].dir;
        int64_t c[3];
        for (int j = 0; j < 3; j++) {
            c[j] = (int64_t)d[0] * mv[j * 4 + 0] + (int64_t)d[1] * mv[j * 4 + 1] + (int64_t)d[2] * mv[j * 4 + 2];
        }
        int64_t big = 0;
        for (int j = 0; j < 3; j++) {
            int64_t a = c[j] < 0 ? -c[j] : c[j];
            if (a > big) big = a;
        }
        if (!big) {
            coeff[i][0] = coeff[i][1] = coeff[i][2] = 0;
            continue;
        }
        int32_t s[3];
        int sh = 0;
        while ((big >> sh) >= (1 << 15)) sh++;
        if (!sh)
            while (sh > -16 && (big << -sh) < (1 << 14)) sh--; /* small vectors keep 15 bits too */
        for (int j = 0; j < 3; j++) s[j] = (int32_t)(sh >= 0 ? c[j] >> sh : c[j] * ((int64_t)1 << -sh));
        uint32_t len = isqrt32((uint32_t)(s[0] * s[0]) + (uint32_t)(s[1] * s[1]) + (uint32_t)(s[2] * s[2]));
        if (!len) {
            coeff[i][0] = coeff[i][1] = coeff[i][2] = 0;
            continue;
        }
        int32_t inv = (int32_t)((1u << 28) / len); /* len >= 2^14: inv <= 2^14, s * inv < 2^29 */
        for (int j = 0; j < 3; j++) coeff[i][j] = (s[j] * inv) >> 16;
    }
}

void light_vertex(const RspLights *l, const int32_t coeff[RSP_LIGHTS_MAX][3], int8_t nx, int8_t ny, int8_t nz,
                  uint8_t out_rgb[3]) {
    /* the three channels in registers (an array of them lived on the stack) */
    const RspLight *sl = l->slot;
    int n = l->count;
    int32_t r = sl[n].col[0], g = sl[n].col[1], b = sl[n].col[2];
    for (int i = 0; i < n; i++) {
        const int32_t *c = coeff[i];
        /* / 127 without a divide (the ARM9 has none): * 516 >> 16, |dot| <= 3 * 127 * 4096 keeps it in 32 bits */
        int32_t in = ((nx * c[0] + ny * c[1] + nz * c[2]) * 516) >> 16; /* Q12 */
        if (in <= 0) continue;
        const uint8_t *col = sl[i].col;
        r += (in * col[0]) >> 12, g += (in * col[1]) >> 12, b += (in * col[2]) >> 12;
    }
    out_rgb[0] = (uint8_t)(r > 255 ? 255 : r), out_rgb[1] = (uint8_t)(g > 255 ? 255 : g);
    out_rgb[2] = (uint8_t)(b > 255 ? 255 : b);
}
