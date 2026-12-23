#ifndef TEX_PACK_H
#define TEX_PACK_H

#include <stdint.h>

/* DS TEXIMAGE_PARAM format codes. */
enum { GE_TEX_NONE = 0, GE_TEX_A3I5 = 1, GE_TEX_PAL16 = 3, GE_TEX_PAL256 = 4, GE_TEX_A5I3 = 6, GE_TEX_RGB5A1 = 7 };

typedef struct {
    uint8_t format;
    uint8_t log_w, log_h; /* DS size = 8 << log, 0..7 */
    uint32_t bytes;
} TexPacked;

/* IA and I (partial alpha, gray) -> A5I3 with a fixed 8-gray palette; the rest -> RGB5A1. */
int tex_format_for(uint8_t n64_fmt);

/* RGBA8888 w x h -> DS texture padded to powers of two (min 8, max 1024) with transparent texels.
 * 0 ok, -1 too big for cap or for the DS. */
int tex_pack(const uint8_t *rgba, int w, int h, int format, uint8_t *out, uint32_t cap, TexPacked *info);

/* Palette indices (one byte per texel) -> GE_TEX_PAL16 (4 bpp, low nibble = left texel) or GE_TEX_PAL256,
 * padded like tex_pack; any other format is copied as one byte per texel (GE_TEX_A3I5). 0 ok, -1 too big. */
int tex_pack_indices(const uint8_t *idx, int w, int h, int format, uint8_t *out, uint32_t cap, TexPacked *info);
/* 16-bit DS texels, padded the same way */
int tex_pack_rgb5a1(const uint16_t *px, int w, int h, uint8_t *out, uint32_t cap, TexPacked *info);

#endif
