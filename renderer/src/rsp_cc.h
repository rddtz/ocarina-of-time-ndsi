#ifndef RSP_CC_H
#define RSP_CC_H

#include <stdint.h>

typedef struct {
    uint8_t shade[4], prim[4], env[4], prim_lod;
} CcInputs;

/* Evaluates (a-b)*c+d per channel with TEXEL0 = TEXEL1 = 255: the DS can only
 * modulate texture by vertex color, so the result is the color to modulate with.
 * combine: (w0 & 0xFFFFFF) << 32 | w1. The second cycle uses the first as COMBINED. */
void cc_eval(uint64_t combine, int two_cycle, const CcInputs *in, uint8_t out_rgba[4]);
/* TEXEL0/TEXEL1 or their alphas appear in a slot that is evaluated */
int cc_uses_texture(uint64_t combine, int two_cycle);

#endif
