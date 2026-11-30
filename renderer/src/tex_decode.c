/* N64 texture formats -> RGBA8888. Reads bytes in N64 order, one at a time. */
#include "tex_decode.h"
#include "n64_gbi.h"

static uint8_t s5(uint32_t v) {
    return (uint8_t)((v << 3) | (v >> 2));
}

static uint8_t s3(uint32_t v) {
    return (uint8_t)((v << 5) | (v << 2) | (v >> 1));
}

int tex_swap64; /* DSi game build: asset textures are C u64 arrays, byte i of the N64 data is at i ^ 7 */

uint8_t tex_byte(const uint8_t *p) {
    return tex_swap64 ? *(const uint8_t *)((uintptr_t)p ^ 7u) : *p;
}

static void rgba5551(uint16_t c, uint8_t *o) {
    o[0] = s5(c >> 11);
    o[1] = s5((c >> 6) & 31);
    o[2] = s5((c >> 1) & 31);
    o[3] = (c & 1) ? 255 : 0;
}

static void gray(uint8_t i, uint8_t a, uint8_t *o) {
    o[0] = o[1] = o[2] = i;
    o[3] = a;
}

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

int tex_decode_rgba8888(const TexDesc *d, uint8_t *out, uint32_t out_texels) {
    int bits = texel_bits(d->fmt, d->siz);
    if (!bits || !d->addr) return -1;
    if (d->fmt == G_IM_FMT_CI && !d->tlut) return -1;
    if ((uint32_t)d->width * d->height > out_texels) return -1;

    for (uint32_t y = 0; y < d->height; y++) {
        const uint8_t *row = d->addr + y * d->line_bytes;
        for (uint32_t x = 0; x < d->width; x++, out += 4) {
            const uint8_t *p = row + x * bits / 8;
            uint32_t nib = (x & 1) ? (tex_byte(p) & 15) : (tex_byte(p) >> 4);
            switch (d->fmt) {
                case G_IM_FMT_RGBA:
                    if (bits == 16) {
                        rgba5551((uint16_t)((tex_byte(p) << 8) | tex_byte(p + 1)), out);
                    } else {
                        out[0] = tex_byte(p), out[1] = tex_byte(p + 1), out[2] = tex_byte(p + 2), out[3] = tex_byte(p + 3);
                    }
                    break;
                case G_IM_FMT_CI:
                    rgba5551(d->tlut[bits == 4 ? nib : tex_byte(p)], out);
                    break;
                case G_IM_FMT_IA:
                    if (bits == 4) {
                        gray(s3(nib >> 1), (nib & 1) ? 255 : 0, out);
                    } else if (bits == 8) {
                        gray((uint8_t)((tex_byte(p) >> 4) * 17), (uint8_t)((tex_byte(p) & 15) * 17), out);
                    } else {
                        gray(tex_byte(p), tex_byte(p + 1), out);
                    }
                    break;
                default: /* G_IM_FMT_I: intensity is also alpha, as gfx_pc.c */
                    if (bits == 4) {
                        gray((uint8_t)(nib * 17), (uint8_t)(nib * 17), out);
                    } else {
                        gray(tex_byte(p), tex_byte(p), out);
                    }
                    break;
            }
        }
    }
    return 0;
}

int tex_decode_ci_indices(const TexDesc *d, uint8_t *out, uint32_t out_texels) {
    if (d->fmt != G_IM_FMT_CI || !d->addr) return -1;
    if (d->siz != G_IM_SIZ_4b && d->siz != G_IM_SIZ_8b) return -1;
    if ((uint32_t)d->width * d->height > out_texels) return -1;
    int four = d->siz == G_IM_SIZ_4b;
    for (uint32_t y = 0; y < d->height; y++) {
        const uint8_t *row = d->addr + y * d->line_bytes;
        for (uint32_t x = 0; x < d->width; x++) {
            uint8_t b = tex_byte(row + (four ? x / 2 : x));
            *out++ = four ? ((x & 1) ? (b & 15) : (b >> 4)) : b;
        }
    }
    return 0;
}
