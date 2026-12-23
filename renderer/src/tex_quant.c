/* RGBA8888 with partial alpha -> DS A3I5: a 32-color palette (median cut) and 3-bit alpha per texel.
 * The DS's RGB5A1 has 1-bit alpha; textures blended per texel on the N64 (title logo, effects) need this. */
#include <stdlib.h>
#include <string.h>
#include "tex_quant.h"
#include "tex_decode.h"
#include "tex_pack.h"
#include "n64_gbi.h"

#ifdef __arm__
#define BIG_BSS __attribute__((section(".twl_bss"))) /* DSi main RAM: the DS part (3.5 MB) is nearly full */
#else
#define BIG_BSS
#endif

TEX_HOT int tex_has_partial_alpha(const uint8_t *rgba, int n) {
    int partial = 0;
    for (int i = 0; i < n; i++) partial += rgba[i * 4 + 3] >= 24 && rgba[i * 4 + 3] <= 231;
    return partial > n / 16;
}

int tex_quant_a3i5(const uint8_t *rgba, int w, int h, uint8_t *out, uint16_t pal[32]) {
    return tex_quant_pal(rgba, w * h, 32, out, pal);
}

typedef struct { int start, count, range, ch; } QBox; /* its widest channel */

TEX_HOT static void box_range(const uint8_t *rgba, const uint16_t *list, QBox *b) {
    uint32_t lo0 = 255, lo1 = 255, lo2 = 255, hi0 = 0, hi1 = 0, hi2 = 0;
    const uint16_t *p = list + b->start, *e = p + b->count;
    b->range = 0, b->ch = 0;
    if (b->count < 2) return;
    while (p < e) {
        const uint8_t *s = rgba + *p++ * 4u;
        uint32_t v0 = s[0], v1 = s[1], v2 = s[2];
        if (v0 < lo0) lo0 = v0;
        if (v0 > hi0) hi0 = v0;
        if (v1 < lo1) lo1 = v1;
        if (v1 > hi1) hi1 = v1;
        if (v2 < lo2) lo2 = v2;
        if (v2 > hi2) hi2 = v2;
    }
    b->range = (int)(hi0 - lo0);
    if ((int)(hi1 - lo1) > b->range) b->range = (int)(hi1 - lo1), b->ch = 1;
    if ((int)(hi2 - lo2) > b->range) b->range = (int)(hi2 - lo2), b->ch = 2;
}

/* the box's texels by rising value of its widest channel (counting sort, stable) */
TEX_HOT static void box_sort(const uint8_t *rgba, uint16_t *list, const QBox *b) {
    static BIG_BSS uint16_t tmp[TEX_DECODE_MAX_TEXELS];
    static uint16_t at[256]; /* not on the stack: it is DTCM and nearly full */
    const uint8_t *v = rgba + b->ch;
    uint16_t *p = list + b->start;
    int n = b->count, sum = 0;
    memset(at, 0, sizeof at);
    for (int i = 0; i < n; i++) at[v[p[i] * 4u]]++;
    for (int i = 0; i < 256; i++) {
        int c = at[i];
        at[i] = (uint16_t)sum, sum += c;
    }
    for (int i = 0; i < n; i++) tmp[at[v[p[i] * 4u]]++] = p[i];
    memcpy(p, tmp, (size_t)n * sizeof *p);
}

TEX_HOT int tex_quant_pal(const uint8_t *rgba, int n, int ncolors, uint8_t *out, uint16_t *pal) {
    static BIG_BSS uint16_t list[TEX_DECODE_MAX_TEXELS];
    static QBox box[32];
    int m = 0, nbox = 1, ibits = ncolors == 8 ? 3 : 5;
    if (ncolors != 8 && ncolors != 32) return -1;
    if (n > (int)TEX_DECODE_MAX_TEXELS) return -1;
    for (int i = 0; i < n; i++)
        if (rgba[i * 4 + 3] >= 16) list[m++] = (uint16_t)i;
    box[0].start = 0, box[0].count = m;
    box_range(rgba, list, &box[0]);
    while (nbox < ncolors) {
        int best = 0;
        for (int b = 1; b < nbox; b++)
            if (box[b].range > box[best].range) best = b;
        if (!box[best].range) break;
        box_sort(rgba, list, &box[best]);
        int half = box[best].count / 2;
        box[nbox].start = box[best].start + half;
        box[nbox].count = box[best].count - half;
        box[best].count = half;
        box_range(rgba, list, &box[best]);
        box_range(rgba, list, &box[nbox]);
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
    static uint32_t cnt[256];
    memset(cnt, 0, sizeof cnt);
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

/* Exact palette: every texel's BGR555 color, the texels with alpha < 128 all on index 0 (*c0t = 1: color 0
 * transparent). -1 when there are more than max colors (the caller takes another format). */
TEX_HOT int tex_exact_pal(const uint8_t *rgba, int n, int max, uint8_t *idx, uint16_t *pal, int *c0t) {
    int count = 0, transparent = 0;
    for (int i = 0; i < n; i++) transparent |= rgba[i * 4 + 3] < 128;
    if (transparent) pal[count++] = 0;
    int last = -1, last_i = 0;
    for (int i = 0; i < n; i++) {
        const uint8_t *s = rgba + i * 4;
        if (s[3] < 128) {
            idx[i] = 0;
            continue;
        }
        int c = (s[0] >> 3) | (s[1] >> 3) << 5 | (s[2] >> 3) << 10;
        if (c == last) { /* runs of one color are common */
            idx[i] = (uint8_t)last_i;
            continue;
        }
        int k = transparent;
        while (k < count && pal[k] != c) k++;
        if (k == count) {
            if (count == max) return -1;
            pal[count++] = (uint16_t)c;
        }
        idx[i] = (uint8_t)k, last = c, last_i = k;
    }
    for (int k = count; k < max; k++) pal[k] = 0;
    *c0t = transparent;
    return 0;
}

/* Gray textures (I8, IA8, IA16 seen opaque or cut out): index = gray level in one fixed 256-gray ramp, shared by
 * every such texture; index 0 transparent when some texel is (gray 0 then uses index 1, the same black).
 * -1 when a visible texel is not gray. */
TEX_HOT int tex_gray_pal(const uint8_t *rgba, int n, uint8_t *idx, uint16_t pal[256], int *c0t) {
    int transparent = 0;
    for (int i = 0; i < n; i++) {
        const uint8_t *s = rgba + i * 4;
        if (s[3] < 128) {
            transparent = 1;
            continue;
        }
        if (s[0] != s[1] || s[0] != s[2]) return -1;
    }
    for (int i = 0; i < n; i++) {
        const uint8_t *s = rgba + i * 4;
        idx[i] = s[3] < 128 ? 0 : s[0] ? s[0] : (uint8_t)transparent;
    }
    for (int k = 0; k < 256; k++) {
        int v = k >> 3;
        pal[k] = (uint16_t)(v | v << 5 | v << 10);
    }
    *c0t = transparent;
    return 0;
}

/* tex_choose_format for an RGBA16 texture already in DS texels (tex_decode_rgb5a1): the same choice, palette and
 * indices. GE_TEX_RGB5A1: px is the texture */
TEX_HOT int tex_choose_rgb5a1(const uint16_t *px, int n, int clear, int gray, uint8_t *idx, uint16_t pal[256], int *ncol, int *c0t) {
    int count = 0, last_i = 0, i;
    uint32_t last = 0x10000;
    *c0t = clear, *ncol = 0;
    if (clear) pal[count++] = 0;
    for (i = 0; i < n; i++) {
        uint32_t c = px[i];
        if (!(c & 0x8000)) {
            idx[i] = 0;
            continue;
        }
        if (c != last) {
            int k = clear;
            while (k < count && pal[k] != (c & 0x7FFF)) k++;
            if (k == count) {
                if (count == 16) break;
                pal[count++] = (uint16_t)(c & 0x7FFF);
            }
            last = c, last_i = k;
        }
        idx[i] = (uint8_t)last_i;
    }
    if (i == n) {
        while (count < 16) pal[count++] = 0;
        return *ncol = 16, GE_TEX_PAL16;
    }
    if (!gray) return *c0t = 0, GE_TEX_RGB5A1;
    for (i = 0; i < n; i++) {
        uint32_t v = px[i] & 31;
        idx[i] = !(px[i] & 0x8000) ? 0 : v ? (uint8_t)(v << 3 | v >> 2) : (uint8_t)clear;
    }
    for (int k = 0; k < 256; k++) pal[k] = (uint16_t)((k >> 3) * 0x421);
    return *ncol = 256, GE_TEX_PAL256;
}

/* One chooser for every direct-color texture. The draw's alpha mode first: ignored (opaque), a 1-bit cutout
 * (alpha compare, TEX_EDGE coverage), or blending; alpha_only loads the texels white. Without partial alpha the
 * colors load exactly: up to 16 in a 16-color palette (as small as an N64 I4/CI4), only grays in the 256-gray
 * ramp, else RGB5A1. Only blended partial alpha takes the reduced formats (A3I5: 32 colors, A5I3: 8 grays).
 * rgba is adjusted in place; *ncol: palette entries in pal (0: none, rgba is packed by tex_pack). */
TEX_HOT int tex_choose_format(const TexDesc *d, uint8_t *rgba, int n, uint8_t *idx, uint16_t pal[256], int *ncol, int *c0t) {
    uint32_t *px = (uint32_t *)(void *)rgba;
    for (int i = 0; i < n && (d->alpha_only || d->opaque || d->alpha_cut); i++) {
        uint32_t v = px[i];
        if (d->alpha_only) v |= 0x00FFFFFFu;
        if (d->opaque) v |= 0xFF000000u;
        else if (d->alpha_cut) v = (v & 0x00FFFFFFu) | ((v >> 31) ? 0xFF000000u : 0);
        px[i] = v;
    }
    *ncol = 0, *c0t = 0;
    if (!d->opaque && !d->alpha_cut && tex_has_partial_alpha(rgba, n)) {
        if (d->fmt == G_IM_FMT_I || d->fmt == G_IM_FMT_IA) return GE_TEX_A5I3; /* fixed gray palette, tex_pack */
        if (tex_quant_a3i5(rgba, d->width, d->height, idx, pal)) return -1;
        *ncol = 32;
        return GE_TEX_A3I5;
    }
    if (!tex_exact_pal(rgba, n, 16, idx, pal, c0t)) return *ncol = 16, GE_TEX_PAL16;
    if (!tex_gray_pal(rgba, n, idx, pal, c0t)) return *ncol = 256, GE_TEX_PAL256;
    return GE_TEX_RGB5A1;
}
