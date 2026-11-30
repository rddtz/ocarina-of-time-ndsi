/* RGBA8888 with partial alpha -> DS A3I5: a 32-color palette (median cut) and 3-bit alpha per texel.
 * The DS's RGB5A1 has 1-bit alpha; textures blended per texel on the N64 (title logo, effects) need this. */
#include <stdlib.h>
#include <string.h>
#include "tex_quant.h"
#include "tex_decode.h"

static const uint8_t *sRgba;
static int sCh;
static int cmp_ch(const void *a, const void *b) {
    return (int)sRgba[*(const uint16_t *)a * 4 + sCh] - (int)sRgba[*(const uint16_t *)b * 4 + sCh];
}

int tex_has_partial_alpha(const uint8_t *rgba, int n) {
    int partial = 0;
    for (int i = 0; i < n; i++) partial += rgba[i * 4 + 3] >= 24 && rgba[i * 4 + 3] <= 231;
    return partial > n / 16;
}

int tex_quant_a3i5(const uint8_t *rgba, int w, int h, uint8_t *out, uint16_t pal[32]) {
    return tex_quant_pal(rgba, w * h, 32, out, pal);
}

int tex_quant_pal(const uint8_t *rgba, int n, int ncolors, uint8_t *out, uint16_t *pal) {
    static uint16_t list[TEX_DECODE_MAX_TEXELS];
    struct { int start, count; } box[32];
    int m = 0, nbox = 1, ibits = ncolors == 8 ? 3 : 5;
    if (ncolors != 8 && ncolors != 32) return -1;
    if (n > (int)TEX_DECODE_MAX_TEXELS) return -1;
    for (int i = 0; i < n; i++)
        if (rgba[i * 4 + 3] >= 16) list[m++] = (uint16_t)i;
    box[0].start = 0, box[0].count = m;
    sRgba = rgba;
    while (nbox < ncolors) {
        int best = -1, best_range = 0, best_ch = 0;
        for (int b = 0; b < nbox; b++) {
            if (box[b].count < 2) continue;
            for (int ch = 0; ch < 3; ch++) {
                int lo = 255, hi = 0;
                for (int k = 0; k < box[b].count; k++) {
                    int v = rgba[list[box[b].start + k] * 4 + ch];
                    if (v < lo) lo = v;
                    if (v > hi) hi = v;
                }
                if (hi - lo > best_range) best_range = hi - lo, best = b, best_ch = ch;
            }
        }
        if (best < 0) break;
        sCh = best_ch;
        qsort(list + box[best].start, (size_t)box[best].count, sizeof(uint16_t), cmp_ch);
        int half = box[best].count / 2;
        box[nbox].start = box[best].start + half;
        box[nbox].count = box[best].count - half;
        box[best].count = half;
        nbox++;
    }
    memset(out, 0, (size_t)n); /* index 0, alpha 0: transparent */
    memset(pal, 0, (size_t)ncolors * sizeof(uint16_t));
    for (int b = 0; b < nbox; b++) {
        uint32_t sum[3] = {0, 0, 0};
        for (int k = 0; k < box[b].count; k++)
            for (int ch = 0; ch < 3; ch++) sum[ch] += rgba[list[box[b].start + k] * 4 + ch];
        if (box[b].count) {
            uint32_t r = sum[0] / box[b].count, g = sum[1] / box[b].count, bl = sum[2] / box[b].count;
            pal[b] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((bl >> 3) << 10));
        }
        for (int k = 0; k < box[b].count; k++) {
            int i = list[box[b].start + k];
            out[i] = (uint8_t)(b | (rgba[i * 4 + 3] >> ibits) << ibits);
        }
    }
    return 0;
}
