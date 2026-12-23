#ifndef TEX_QUANT_H
#define TEX_QUANT_H

#include <stdint.h>
#include "tex_decode.h"

/* more than 1/16 of the texels are neither (nearly) transparent nor opaque */
int tex_has_partial_alpha(const uint8_t *rgba, int n);
/* RGBA8888 -> one A3I5 byte per texel (index bits 0-4, alpha bits 5-7) and a 32-entry BGR555 palette. 0 ok */
int tex_quant_a3i5(const uint8_t *rgba, int w, int h, uint8_t *out, uint16_t pal[32]);
/* n RGBA8888 texels -> ncolors 32: A3I5 bytes, 8: A5I3 bytes (index bits 0-2, alpha bits 3-7); BGR555 palette */
int tex_quant_pal(const uint8_t *rgba, int n, int ncolors, uint8_t *out, uint16_t *pal);
/* n BGR555 pixels -> one palette index per pixel and a 256-entry BGR555 palette */
void tex_quant_bgr555_pal256(const uint16_t *src, int n, uint8_t *out, uint16_t pal[256]);

/* exact palette of at most max colors, alpha < 128 on index 0 (*c0t = 1); -1: more colors */
int tex_exact_pal(const uint8_t *rgba, int n, int max, uint8_t *idx, uint16_t *pal, int *c0t);
/* all visible texels gray: index = gray in a fixed 256-gray ramp, 0 transparent (*c0t = 1); -1: not gray */
int tex_gray_pal(const uint8_t *rgba, int n, uint8_t *idx, uint16_t pal[256], int *c0t);
/* format for a direct-color texture (RGBA, I, IA) under the draw's alpha mode; -1 failed. See tex_quant.c */
int tex_choose_format(const TexDesc *d, uint8_t *rgba, int n, uint8_t *idx, uint16_t pal[256], int *ncol, int *c0t);
/* the same for RGBA16 in DS texels (tex_decode_rgb5a1, its clear and gray) */
int tex_choose_rgb5a1(const uint16_t *px, int n, int clear, int gray, uint8_t *idx, uint16_t pal[256], int *ncol, int *c0t);

#endif
