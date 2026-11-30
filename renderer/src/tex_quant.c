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

/* BGR555 image -> 256-color palette: the 256 most used colors at 4 bits per channel, the other colors mapped to
 * the nearest of them. Palette entries are the mean color of their bin. */
static uint16_t sBinCount[4096];
static uint8_t sBinMap[4096];
static uint16_t sBinOrder[4096];
static int cmp_bin(const void *a, const void *b) {
    return (int)sBinCount[*(const uint16_t *)b] - (int)sBinCount[*(const uint16_t *)a];
}

static int bin_of(uint16_t c) {
    return ((c >> 1) & 15) | ((c >> 6) & 15) << 4 | ((c >> 11) & 15) << 8;
}

void tex_quant_bgr555_pal256(const uint16_t *src, int n, uint8_t *out, uint16_t pal[256]) {
    static uint32_t sum[256][3];
    int used = 0;
    memset(sBinCount, 0, sizeof sBinCount);
    for (int i = 0; i < n; i++) {
        int b = bin_of(src[i]);
        if (sBinCount[b] == 0) sBinOrder[used++] = (uint16_t)b;
        if (sBinCount[b] < 0xFFFF) sBinCount[b]++;
    }
    qsort(sBinOrder, (size_t)used, sizeof sBinOrder[0], cmp_bin);
    int k = used < 256 ? used : 256;
    for (int i = 0; i < used; i++) {
        int b = sBinOrder[i], best = i;
        if (i >= k) {
            int r = b & 15, g = (b >> 4) & 15, bl = b >> 8, bd = 1 << 30;
            for (int j = 0; j < k; j++) {
                int p = sBinOrder[j], dr = (p & 15) - r, dg = ((p >> 4) & 15) - g, db = (p >> 8) - bl;
                int d = dr * dr + dg * dg + db * db;
                if (d < bd) bd = d, best = j;
            }
        }
        sBinMap[b] = (uint8_t)best;
    }
    memset(sum, 0, sizeof sum);
    uint32_t cnt[256] = {0};
    for (int i = 0; i < n; i++) {
        uint16_t c = src[i];
        int p = sBinMap[bin_of(c)];
        out[i] = (uint8_t)p;
        sum[p][0] += c & 31, sum[p][1] += (c >> 5) & 31, sum[p][2] += (c >> 10) & 31;
        cnt[p]++;
    }
    for (int p = 0; p < 256; p++) {
        uint32_t m = cnt[p] ? cnt[p] : 1;
        pal[p] = (uint16_t)((sum[p][0] / m) | (sum[p][1] / m) << 5 | (sum[p][2] / m) << 10);
    }
}
