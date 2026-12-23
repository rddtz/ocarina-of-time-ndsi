#ifndef TEX_DECODE_H
#define TEX_DECODE_H

#include <stdint.h>

/* One N64 texture as the RDP would sample it. Bytes are in N64 order. */
typedef struct {
    const uint8_t *addr;
    uint8_t fmt, siz;       /* G_IM_FMT_*, G_IM_SIZ_* */
    uint16_t width, height; /* texels */
    uint16_t line_bytes;    /* source row stride */
    const uint16_t *tlut;   /* CI only: first entry of the palette in use (rgba5551, host order) */
    uint8_t cms, cmt, masks, maskt;
    uint32_t tlut_gen;      /* changes whenever the palette contents may have; 0 = unknown */
    uint32_t tlut_hash;     /* FNV-1a of the palette in use (16 or 256 entries); 0 = unknown */
    uint8_t opaque;         /* the render mode ignores texel alpha: load it with alpha 255 (tex_cache) */
    uint8_t alpha_cut;      /* texel alpha only cuts out (alpha compare, coverage x alpha), no blending: 1 bit */
    uint8_t alpha_only;     /* the combiner's color reads no texel: load the texels white */
} TexDesc;

#define TEX_DECODE_MAX_TEXELS (64u * 64u * 4u) /* 16384 texels, 64 KiB as RGBA8888 */

#ifdef __arm__
#define TEX_HOT __attribute__((target("arm"), optimize("O3", "no-tree-loop-distribute-patterns"))) /* per-texel loops */
#else
#define TEX_HOT
#endif

/* Writes width*height RGBA8888 texels, row-major. 0 ok, -1 unsupported or too big. */
extern int tex_swap64;          /* read N64 bytes at address ^ 7 (u64-swapped asset data) */
static inline uint8_t tex_byte(const uint8_t *p) {
    return tex_swap64 ? *(const uint8_t *)((uintptr_t)p ^ 7u) : *p;
}
/* CI4/CI8 -> one palette index per texel, row-major. 0 ok */
int tex_decode_ci_indices(const TexDesc *d, uint8_t *out, uint32_t out_texels);
int tex_decode_rgba8888(const TexDesc *d, uint8_t *out, uint32_t out_texels);
/* RGBA16 -> BGR555 with alpha in bit 15. *clear: a texel is transparent; *gray: all visible ones are gray. -1: not RGBA16 */
int tex_decode_rgb5a1(const TexDesc *d, uint16_t *out, uint32_t out_texels, int *clear, int *gray);

#endif
