/* Pre-rendered room backgrounds: the 3DS port's JPEG decoder (game/port/src/jpeg_port.c). Its bit reader,
 * Huffman tables and swizzled in-place layout are used as they are (the DSi asset blobs are ARM-compiled
 * u64 arrays like the 3DS ones); its decode() is redone here in fixed point, since the ARM9 has no FPU
 * (soft float: 2.3 s per picture). Same model: exact separable IDCT (Q12 coefficients), chroma replicated,
 * JFIF YCbCr -> RGB truncated to 5 bits.
 * The tables (~9 KB) live on the stack, more than the main thread's DTCM stack has left: the decoder runs
 * on a thread of its own with a stack in main RAM while the caller waits. */
#include <nds.h>
#include <stdint.h>

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC target("arm") /* the decoder loops: ARM code runs them faster than Thumb */
#define decode decode_float
#define PortJpeg_DecodeRoomImageInPlace port_jpeg_decode_float
#include "../../game/port/src/jpeg_port.c"
#undef decode
#undef PortJpeg_DecodeRoomImageInPlace

extern uint32_t (*rsp_prof_clock)(void); /* bus cycles, 33.5 MHz */
unsigned gDsiJpegMs; /* the last picture's decode time (stats screen) */

typedef struct {
    int id, h, v, tq, td, ta, pred;
    int bw, bh;      /* size in blocks */
    int16_t *plane;  /* bw*8 x bh*8 samples, Q4 (level-shifted for Y) */
} CompFx;

static int16_t sIdctQ12[8][8]; /* [u][x] */

static void idct_fx_init(void) {
    idct_init();
    for (int u = 0; u < 8; u++)
        for (int x = 0; x < 8; x++) sIdctQ12[u][x] = (int16_t)lrintf(sIdctM[u][x] * 4096.0f);
}

/* in: dequantized natural-order coefficients; out: 8x8 Q4 samples into plane at (ox, oy) */
__attribute__((target("arm"))) static void idct_fx(const int32_t in[64], int16_t *plane, int stride, int ox, int oy,
                                                   int32_t level4) {
    int32_t tmp[8][8]; /* Q3 */
    int rows = 0;      /* rows of coefficients (u) holding a nonzero value */
    for (int u = 0; u < 8; u++) {
        const int32_t *row = in + u * 8;
        int nz = 0;
        for (int v = 0; v < 8; v++) nz |= row[v];
        if (!nz) continue;
        rows |= 1 << u;
        for (int x = 0; x < 8; x++) {
            int32_t s = 0;
            for (int v = 0; v < 8; v++) s += row[v] * sIdctQ12[v][x];
            tmp[u][x] = (s + 256) >> 9;
        }
    }
    for (int y = 0; y < 8; y++) {
        int16_t *o = plane + (oy + y) * stride + ox;
        for (int x = 0; x < 8; x++) {
            int32_t s = 0;
            for (int u = 0, m = rows; m; u++, m >>= 1)
                if (m & 1) s += tmp[u][x] * sIdctQ12[u][y];
            o[x] = (int16_t)(((s + 1024) >> 11) + level4);
        }
    }
}

/* canonical Huffman decoding by code length (JPEG F.2.2.3) instead of a scan of all codes */
typedef struct {
    int32_t maxcode[18]; /* largest code of each length, -1: none */
    int16_t valptr[17];  /* index in Huff.sym of the first code of each length */
    uint16_t mincode[17];
} HuffFast;

static void huff_fast_build(const Huff *h, HuffFast *f) {
    int k = 0;
    for (int l = 1; l <= 16; l++) {
        f->valptr[l] = (int16_t)k;
        f->mincode[l] = k < h->n ? h->code[k] : 0;
        while (k < h->n && h->len[k] == l) k++;
        f->maxcode[l] = k > f->valptr[l] ? h->code[k - 1] : -1;
    }
    f->maxcode[17] = 0x7FFFFFFF;
}

static int huff_fast(Bits *b, const Huff *h, const HuffFast *f) {
    int32_t code = bits_bit(b);
    int l = 1;
    while (l <= 16 && code > f->maxcode[l]) {
        code = (code << 1) | bits_bit(b);
        l++;
    }
    if (l > 16) return -1;
    return h->sym[f->valptr[l] + code - f->mincode[l]];
}

/* decode() of jpeg_port.c with integer planes */
static int decode_fx(const uint8_t *d, int len, uint16_t *out) {
    uint16_t qt[4][64];
    Huff ht[2][4];
    CompFx comps[3];
    int nc = 0, w = 0, h = 0, restart = 0, p = 2, i, c, hmax = 1, vmax = 1, mcux, mcuy, mx, my, ok = 0;
    Bits bits;
    memset(ht, 0, sizeof(ht));
    memset(comps, 0, sizeof(comps));
    idct_fx_init();
    while (p + 4 <= len) {
        int m, ln;
        const uint8_t *seg;
        if (d[p] != 0xFF) return 0;
        m = d[p + 1];
        ln = (d[p + 2] << 8) | d[p + 3];
        seg = d + p + 4;
        if (m == 0xDB) {
            for (i = 0; i < ln - 2;) {
                int pq = seg[i] >> 4, tq = seg[i] & 3, k;
                for (k = 0; k < 64; k++) {
                    qt[tq][kZigzag[k]] = pq ? (seg[i + 1 + 2 * k] << 8) | seg[i + 2 + 2 * k] : seg[i + 1 + k];
                }
                i += 1 + (pq ? 128 : 64);
            }
        } else if (m == 0xC0) {
            h = (seg[1] << 8) | seg[2];
            w = (seg[3] << 8) | seg[4];
            nc = seg[5];
            if (nc != 3) return 0;
            for (c = 0; c < nc; c++) {
                comps[c].id = seg[6 + 3 * c];
                comps[c].h = seg[7 + 3 * c] >> 4;
                comps[c].v = seg[7 + 3 * c] & 15;
                comps[c].tq = seg[8 + 3 * c] & 3;
                if (comps[c].h > hmax) hmax = comps[c].h;
                if (comps[c].v > vmax) vmax = comps[c].v;
            }
        } else if (m == 0xC4) {
            for (i = 0; i < ln - 2;) {
                int tc = seg[i] >> 4, th = seg[i] & 3, n = 0, l, k, code = 0;
                Huff *hh = &ht[tc & 1][th];
                const uint8_t *counts = seg + i + 1;
                for (l = 0; l < 16; l++) n += counts[l];
                hh->n = n;
                for (l = 1, k = 0; l <= 16; l++, code <<= 1) {
                    int j;
                    for (j = 0; j < counts[l - 1]; j++, k++) {
                        hh->code[k] = (uint16_t)code++;
                        hh->len[k] = (uint8_t)l;
                        hh->sym[k] = seg[i + 17 + k];
                    }
                }
                i += 17 + n;
            }
        } else if (m == 0xDD) {
            restart = (seg[0] << 8) | seg[1];
        } else if (m == 0xDA) {
            int ns = seg[0];
            for (i = 0; i < ns; i++) {
                for (c = 0; c < nc; c++) {
                    if (comps[c].id == seg[1 + 2 * i]) {
                        comps[c].td = seg[2 + 2 * i] >> 4;
                        comps[c].ta = seg[2 + 2 * i] & 15;
                    }
                }
            }
            bits.d = d + p + 2 + ln;
            bits.len = len - (p + 2 + ln);
            bits.p = bits.acc = bits.n = 0;
            ok = 1;
            break;
        } else if (m == 0xC1 || m == 0xC2 || m == 0xC3) {
            return 0; /* not baseline */
        }
        p += 2 + ln;
    }
    if (!ok || w <= 0 || h <= 0) return 0;
    HuffFast hf[2][4];
    for (i = 0; i < 8; i++) huff_fast_build(&ht[i >> 2][i & 3], &hf[i >> 2][i & 3]);
    mcux = (w + 8 * hmax - 1) / (8 * hmax);
    mcuy = (h + 8 * vmax - 1) / (8 * vmax);
    for (c = 0; c < nc; c++) {
        comps[c].bw = mcux * comps[c].h;
        comps[c].bh = mcuy * comps[c].v;
        comps[c].plane = (int16_t *)malloc(sizeof(int16_t) * comps[c].bw * 8 * comps[c].bh * 8);
        if (comps[c].plane == NULL) goto fail;
    }
    for (my = 0; my < mcuy; my++) {
        for (mx = 0; mx < mcux; mx++) {
            int k = my * mcux + mx;
            if (restart && k && k % restart == 0) {
                bits.n = 0; /* byte-align, skip RSTn */
                if (bits.p + 1 < bits.len && bits.d[bits.p] == 0xFF && bits.d[bits.p + 1] >= 0xD0 &&
                    bits.d[bits.p + 1] <= 0xD7) {
                    bits.p += 2;
                }
                for (c = 0; c < nc; c++) comps[c].pred = 0;
            }
            for (c = 0; c < nc; c++) {
                CompFx *cp = &comps[c];
                int by, bx;
                for (by = 0; by < cp->v; by++) {
                    for (bx = 0; bx < cp->h; bx++) {
                        int32_t coef[64];
                        int t, j;
                        memset(coef, 0, sizeof(coef));
                        t = huff_fast(&bits, &ht[0][cp->td], &hf[0][cp->td]);
                        if (t < 0) goto fail;
                        cp->pred += t ? extend(bits_get(&bits, t), t) : 0;
                        coef[0] = cp->pred * qt[cp->tq][0];
                        for (j = 1; j < 64;) {
                            int rs = huff_fast(&bits, &ht[1][cp->ta], &hf[1][cp->ta]), r, s;
                            if (rs < 0) goto fail;
                            r = rs >> 4;
                            s = rs & 15;
                            if (s == 0) {
                                if (r == 15) {
                                    j += 16;
                                    continue;
                                }
                                break;
                            }
                            j += r;
                            if (j > 63) break;
                            coef[kZigzag[j]] = extend(bits_get(&bits, s), s) * qt[cp->tq][kZigzag[j]];
                            j++;
                        }
                        idct_fx(coef, cp->plane, cp->bw * 8, (mx * cp->h + bx) * 8, (my * cp->v + by) * 8,
                                c == 0 ? 128 * 16 : 0);
                    }
                }
            }
        }
    }
    {
        /* Q16 JFIF factors */
        const int32_t kRCr = 91881, kGCb = 22554, kGCr = 46802, kBCb = 116130;
        int x, y;
        static uint16_t sx[3][BG_WIDTH]; /* chroma replicated (nearest): sample column of each pixel */
        for (c = 0; c < 3; c++)
            for (x = 0; x < BG_WIDTH; x++) sx[c][x] = (uint16_t)(x * comps[c].h / hmax);
        for (y = 0; y < BG_HEIGHT; y++) {
            const int16_t *py = comps[0].plane + (y * comps[0].v / vmax) * comps[0].bw * 8;
            const int16_t *pb = comps[1].plane + (y * comps[1].v / vmax) * comps[1].bw * 8;
            const int16_t *pr = comps[2].plane + (y * comps[2].v / vmax) * comps[2].bw * 8;
            for (x = 0; x < BG_WIDTH; x++) {
                int32_t Y, Cb, Cr, rgb[3];
                int k, v5[3];
                if (x >= w || y >= h) {
                    out[y * BG_WIDTH + x] = 1;
                    continue;
                }
                /* chroma replicated (nearest); Q4 samples */
                Y = (int32_t)py[sx[0][x]] << 16;
                Cb = pb[sx[1][x]];
                Cr = pr[sx[2][x]];
                rgb[0] = Y + kRCr * Cr;
                rgb[1] = Y - kGCb * Cb - kGCr * Cr;
                rgb[2] = Y + kBCb * Cb;
                for (k = 0; k < 3; k++) {
                    int iv = rgb[k] >> 20; /* floor: truncation, as measured */
                    v5[k] = (iv < 0 ? 0 : iv > 255 ? 255 : iv) >> 3;
                }
                out[y * BG_WIDTH + x] = (uint16_t)((v5[0] << 11) | (v5[1] << 6) | (v5[2] << 1) | 1);
            }
        }
    }
    for (c = 0; c < nc; c++) free(comps[c].plane);
    return 1;
fail:
    for (c = 0; c < nc; c++) free(comps[c].plane);
    return 0;
}

/* PortJpeg_DecodeRoomImageInPlace of jpeg_port.c, calling decode_fx */
static int decode_entry(void *data) {
    uint8_t *jpg;
    uint16_t *img;
    int x, ok;

    if (data == NULL || ((uintptr_t)data & 7) != 0) return 0;
    if (swz_get(data, 0) != 0xFF || swz_get(data, 1) != 0xD8 || swz_get(data, 2) != 0xFF || swz_get(data, 3) != 0xE0)
        return 0;

    jpg = (uint8_t *)malloc(BG_BYTES);
    img = (uint16_t *)malloc(BG_BYTES);
    if (jpg == NULL || img == NULL) {
        free(jpg);
        free(img);
        return 0;
    }
    /* swz_get / swz_put a word at a time: a u64 holds its 8 logical bytes most significant first */
    uint64_t *words = (uint64_t *)data;
    for (x = 0; x < BG_BYTES / 8; x++) {
        uint64_t v = __builtin_bswap64(words[x]);
        memcpy(jpg + x * 8, &v, 8);
    }
    ok = decode_fx(jpg, BG_BYTES, img);
    free(jpg);
    if (ok) {
        for (x = 0; x < BG_WIDTH * BG_HEIGHT / 4; x++) {
            const uint16_t *q = img + x * 4;
            words[x] = (uint64_t)q[0] << 48 | (uint64_t)q[1] << 32 | (uint32_t)q[2] << 16 | q[3];
        }
    }
    free(img);
    return ok;
}

int PortJpeg_DecodeRoomImageInPlace(void *data) {
    alignas(8) static uint8_t stack[32 * 1024];
    static Thread thread;
    uint32_t t0 = rsp_prof_clock ? rsp_prof_clock() : 0;
    threadPrepare(&thread, decode_entry, data, &stack[sizeof stack], MAIN_THREAD_PRIO);
    threadAttachLocalStorage(&thread, NULL);
    threadStart(&thread);
    int ok = threadJoin(&thread);
    if (ok && rsp_prof_clock) gDsiJpegMs = (rsp_prof_clock() - t0) / 33514;
    return ok;
}
