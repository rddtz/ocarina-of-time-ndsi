/* N64 texture formats -> RGBA8888, palette indices or DS 16-bit texels. */
#include "tex_decode.h"
#include "n64_gbi.h"

static uint8_t s3(uint32_t v) {
    return (uint8_t)((v << 5) | (v << 2) | (v >> 1));
}

int tex_swap64; /* DSi game build: asset textures are C u64 arrays, byte i of the N64 data is at i ^ 7 */


/* Bits per texel, or 0 when the format/size pair is not supported. */
static int texel_bits(uint8_t fmt, uint8_t siz) {
    switch (fmt) {
        case G_IM_FMT_RGBA: return siz == G_IM_SIZ_16b ? 16 : siz == G_IM_SIZ_32b ? 32 : 0;
        case G_IM_FMT_CI: return siz == G_IM_SIZ_4b ? 4 : siz == G_IM_SIZ_8b ? 8 : 0;
        case G_IM_FMT_IA: return siz == G_IM_SIZ_4b ? 4 : siz == G_IM_SIZ_8b ? 8 : siz == G_IM_SIZ_16b ? 16 : 0;
        case G_IM_FMT_I: return siz == G_IM_SIZ_4b ? 4 : siz == G_IM_SIZ_8b ? 8 : 0;
        default: return 0;
    }
}

/* the row loop of one format: b is a source byte, the texel x of it a little-endian word (R in the low byte) */
#define ROWS(STEP, BODY)                                                       \
    for (uint32_t y = 0; y < d->height; y++) {                                 \
        const uint8_t *p = d->addr + y * d->line_bytes;                        \
        for (uint32_t x = 0; x < w; x++, p += (STEP)) { BODY }                 \
    }
/* 4 bits per texel, the left one in the high nibble */
#define ROWS4(EXPR)                                                            \
    for (uint32_t y = 0; y < d->height; y++) {                                 \
        const uint8_t *p = d->addr + y * d->line_bytes;                        \
        for (uint32_t x = 0; x < w; x += 2, p++) {                             \
            uint32_t b = (uint32_t)*(const uint8_t *)((uintptr_t)p ^ sw), v = b >> 4; \
            *o++ = (EXPR);                                                     \
            if (x + 1 < w) v = b & 15, *o++ = (EXPR);                          \
        }                                                                      \
    }
#define BYTE(i) ((uint32_t)*(const uint8_t *)((uintptr_t)(p + (i)) ^ sw))

static inline uint32_t word5551(uint32_t c) {
    uint32_t r = c >> 11 & 31, g = c >> 6 & 31, b = c >> 1 & 31;
    return (r << 3 | r >> 2) | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) << 16 | (c & 1 ? 0xFF000000u : 0);
}

TEX_HOT int tex_decode_rgba8888(const TexDesc *d, uint8_t *out, uint32_t out_texels) {
    int bits = texel_bits(d->fmt, d->siz);
    if (!bits || !d->addr) return -1;
    if (d->fmt == G_IM_FMT_CI && !d->tlut) return -1;
    if ((uint32_t)d->width * d->height > out_texels) return -1;
    uint32_t *o = (uint32_t *)(void *)out, w = d->width, lut[16];
    uintptr_t sw = tex_swap64 ? 7 : 0;
    switch (d->fmt) {
        case G_IM_FMT_RGBA:
            if (bits == 16) ROWS(2, *o++ = word5551(BYTE(0) << 8 | BYTE(1));)
            else ROWS(4, *o++ = BYTE(0) | BYTE(1) << 8 | BYTE(2) << 16 | BYTE(3) << 24;)
            break;
        case G_IM_FMT_CI:
            if (bits == 4) {
                for (int i = 0; i < 16; i++) lut[i] = word5551(d->tlut[i]);
                ROWS4(lut[v])
            } else {
                ROWS(1, *o++ = word5551(d->tlut[BYTE(0)]);)
            }
            break;
        case G_IM_FMT_IA:
            if (bits == 4) {
                for (uint32_t i = 0; i < 16; i++) lut[i] = s3(i >> 1) * 0x010101u | (i & 1 ? 0xFF000000u : 0);
                ROWS4(lut[v])
            } else if (bits == 8) {
                ROWS(1, uint32_t v = BYTE(0); *o++ = (v >> 4) * 0x111111u | (v & 15) * 0x11000000u;)
            } else {
                ROWS(2, *o++ = BYTE(0) * 0x010101u | BYTE(1) << 24;)
            }
            break;
        default: /* G_IM_FMT_I: intensity is also alpha, as gfx_pc.c */
            if (bits == 4) ROWS4(v * 0x11111111u)
            else ROWS(1, *o++ = BYTE(0) * 0x01010101u;)
            break;
    }
    return 0;
}

TEX_HOT int tex_decode_ci_indices(const TexDesc *d, uint8_t *o, uint32_t out_texels) {
    if (d->fmt != G_IM_FMT_CI || !d->addr) return -1;
    if (d->siz != G_IM_SIZ_4b && d->siz != G_IM_SIZ_8b) return -1;
    if ((uint32_t)d->width * d->height > out_texels) return -1;
    uint32_t w = d->width;
    uintptr_t sw = tex_swap64 ? 7 : 0;
    if (d->siz == G_IM_SIZ_4b) ROWS4((uint8_t)v)
    else ROWS(1, *o++ = (uint8_t)BYTE(0);)
    return 0;
}

/* RGBA16 -> DS texels (BGR555, alpha in bit 15; opaque: all set). *clear: some texel is transparent, *gray: every
 * visible texel is gray. -1: not RGBA16, or not on halfwords */
TEX_HOT int tex_decode_rgb5a1(const TexDesc *d, uint16_t *o, uint32_t out_texels, int *clear, int *gray) {
    if (d->fmt != G_IM_FMT_RGBA || d->siz != G_IM_SIZ_16b || !d->addr) return -1;
    if (((uintptr_t)d->addr | d->line_bytes) & 1 || (uint32_t)d->width * d->height > out_texels) return -1;
    uint32_t w = d->width, set = d->opaque ? 0x8000u : 0, all = 0x8000u, mixed = 0;
    int swap = tex_swap64;
    for (uint32_t y = 0; y < d->height; y++) {
        uintptr_t p = (uintptr_t)d->addr + y * d->line_bytes;
        for (uint32_t x = 0; x < w; x++, p += 2) {
            uint32_t c;
            if (swap) c = *(const uint16_t *)(p ^ 6);
            else c = (uint32_t)((const uint8_t *)p)[0] << 8 | ((const uint8_t *)p)[1];
            c = c >> 11 | (c >> 1 & 0x3E0) | (c << 9 & 0x7C00) | (c << 15 & 0x8000) | set;
            all &= c;
            if (c & 0x8000) mixed |= c ^ c >> 5;
            *o++ = (uint16_t)c;
        }
    }
    *clear = !all, *gray = !(mixed & 0x3FF);
    return 0;
}
