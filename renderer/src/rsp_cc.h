#ifndef RSP_CC_H
#define RSP_CC_H

#include <stdint.h>

typedef struct {
    uint8_t shade[4], prim[4], env[4], prim_lod;
} CcInputs;

/* A combiner resolved for fixed prim/env: each slot is a constant, a shade channel or a combined channel. */
enum { CC_CONST = 0, CC_SHADE = 1, CC_COMB = 2, CC_TEX0 = 3, CC_TEX1 = 4 };
typedef struct {
    uint8_t kind[2][4][4]; /* [cycle][channel r,g,b,a][slot a,b,c,d] */
    uint8_t val[2][4][4];  /* constant value or channel index */
    uint8_t idx[2][4][4];  /* cc_run register per slot: 0-3 shade, 4-7 first cycle, 8 + cell constant,
                            * 40-43 TEXEL0, 44-47 TEXEL1 (cc_compile_tex) */
    uint8_t k[32];         /* constants by cell (cycle * 16 + channel * 4 + slot) */
    uint8_t two_cycle;
    /* cc_run form: reg[0-3] shade, reg[4-7] first cycle, reg[8 + cell] = k[cell]; per channel an op
     * (CC_OP_*) and its slots as reg indices; a constant channel keeps its value in out_k */
    uint8_t reg[48] __attribute__((aligned(4)));
    uint8_t op[2][4], ri[2][4][4], out_k[2][4];
    uint8_t first; /* cc_run: the first cycle to evaluate (1: the first cycle is constant, preset in reg[4-7]) */
    uint8_t konst; /* cc_run: the result is out_word whatever the inputs */
    uint8_t fast;  /* cc_run: every channel is its shade channel or a constant: (shade & fast_mask) | fast_or */
    uint32_t out_word;
    uint32_t fast_mask, fast_or;
} CcProg;
enum { CC_OP_CONST = 0, CC_OP_COPY, CC_OP_MUL, CC_OP_LERP };

void cc_compile(uint64_t combine, int two_cycle, const CcInputs *in, CcProg *p); /* in->shade unused */
/* uses p->reg as scratch: one program per caller */
void cc_run(CcProg *p, const uint8_t shade[4], uint8_t out_rgba[4]);
/* shade and result packed r | g << 8 | b << 16 | a << 24 */
uint32_t cc_run_word(CcProg *p, uint32_t shade);
/* as cc_compile, but TEXEL0/TEXEL1 are inputs of cc_run_tex instead of 255 */
void cc_compile_tex(uint64_t combine, int two_cycle, const CcInputs *in, CcProg *p);
uint32_t cc_run_tex(CcProg *p, uint32_t shade, uint32_t tex0, uint32_t tex1); /* texels packed as shade */

/* Evaluates (a-b)*c+d per channel with TEXEL0 = TEXEL1 = 255: the DS can only
 * modulate texture by vertex color, so the result is the color to modulate with.
 * combine: (w0 & 0xFFFFFF) << 32 | w1. The second cycle uses the first as COMBINED. */
void cc_eval(uint64_t combine, int two_cycle, const CcInputs *in, uint8_t out_rgba[4]);
/* TEXEL0/TEXEL1 or their alphas appear in a slot that is evaluated */
int cc_uses_texture(uint64_t combine, int two_cycle);
/* bit 0: TEXEL0 (or its alpha) is read, bit 1: TEXEL1 */
int cc_texel_mask(uint64_t combine, int two_cycle, uint8_t prim_lod);
/* the color (not alpha) part reads a texel: otherwise the texture only supplies alpha */
int cc_color_reads_texel(uint64_t combine, int two_cycle);
/* the alpha output depends on a texel's alpha (cc_analyze.c): otherwise no render mode can show texel alpha */
int cc_alpha_reads_texel(uint64_t combine, int two_cycle);

/* p compiled by cc_compile_tex: the texels enter a channel other than as a factor (or two texels meet), so
 * texture * vertex color cannot give the result (tri_bake.c). Bit 0: in the color, bit 1: in the alpha. */
int cc_prog_needs_bake(const CcProg *p);
/* Memo of per-state analysis results (cc_analyze.c): the same few combiner + prim/env states come back many times
 * per frame. Returns the slot for the state; *hit tells whether its value is valid. */
typedef struct {
    uint64_t combine;
    uint32_t prim, env;
    uint8_t two, lod, valid;
    int16_t value;
} CcMemo;
CcMemo *cc_memo_slot(CcMemo *table, unsigned n, uint64_t combine, int two, const CcInputs *in, int *hit);
/* cc_analyze.c: lerp(TEXEL0, TEXEL1, k) * X drawn as two passes; pass-2 alpha 0-31, -1: not that form */
int cc_two_pass_alpha(uint64_t combine, int two, const CcInputs *in);

#endif
