#ifndef RSP_CC_H
#define RSP_CC_H

#include <stdint.h>

typedef struct {
    uint8_t shade[4], prim[4], env[4], prim_lod;
} CcInputs;

/* A combiner resolved for fixed prim/env: each slot is a constant, a shade channel or a combined channel. */
enum { CC_CONST = 0, CC_SHADE = 1, CC_COMB = 2 };
typedef struct {
    uint8_t kind[2][4][4]; /* [cycle][channel r,g,b,a][slot a,b,c,d] */
    uint8_t val[2][4][4];  /* constant value or channel index */
    uint8_t idx[2][4][4];  /* cc_run register per slot: 0-3 shade, 4-7 first cycle, 8 + cell constant */
    uint8_t k[32];         /* constants by cell (cycle * 16 + channel * 4 + slot) */
    uint8_t two_cycle;
} CcProg;

void cc_compile(uint64_t combine, int two_cycle, const CcInputs *in, CcProg *p); /* in->shade unused */
void cc_run(const CcProg *p, const uint8_t shade[4], uint8_t out_rgba[4]);

/* Evaluates (a-b)*c+d per channel with TEXEL0 = TEXEL1 = 255: the DS can only
 * modulate texture by vertex color, so the result is the color to modulate with.
 * combine: (w0 & 0xFFFFFF) << 32 | w1. The second cycle uses the first as COMBINED. */
void cc_eval(uint64_t combine, int two_cycle, const CcInputs *in, uint8_t out_rgba[4]);
/* TEXEL0/TEXEL1 or their alphas appear in a slot that is evaluated */
int cc_uses_texture(uint64_t combine, int two_cycle);
/* bit 0: TEXEL0 (or its alpha) is read, bit 1: TEXEL1 */
int cc_texel_mask(uint64_t combine, int two_cycle);
/* the color (not alpha) part reads a texel: otherwise the texture only supplies alpha */
int cc_color_reads_texel(uint64_t combine, int two_cycle);

#endif
