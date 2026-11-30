/* Color combiner, reduced to what DS vertex color modulation can express. */
#include "rsp_cc.h"
#include "n64_gbi.h"
#include <string.h>

#define F(v, sh, n) ((int)(((v) >> (sh)) & ((1u << (n)) - 1)))

typedef struct {
    int a, b, c, d;    /* RGB slots */
    int aa, ab, ac, ad; /* alpha slots */
} CcCycle;

static void unpack(uint64_t cm, int cycle, CcCycle *k) {
    uint32_t w0 = (uint32_t)(cm >> 32), w1 = (uint32_t)cm;
    if (cycle == 0) {
        k->a = F(w0, 20, 4), k->c = F(w0, 15, 5), k->aa = F(w0, 12, 3), k->ac = F(w0, 9, 3);
        k->b = F(w1, 28, 4), k->d = F(w1, 15, 3), k->ab = F(w1, 12, 3), k->ad = F(w1, 9, 3);
    } else {
        k->a = F(w0, 5, 4), k->c = F(w0, 0, 5);
        k->b = F(w1, 24, 4), k->aa = F(w1, 21, 3), k->ac = F(w1, 18, 3);
        k->d = F(w1, 6, 3), k->ab = F(w1, 3, 3), k->ad = F(w1, 0, 3);
    }
}

/* (a - b) * c / 255 rounded half away from zero, + d, clamped. The ARM9 has no divide instruction:
 * u / 255 == (u + (u >> 8) + 1) >> 8 for 0 <= u <= 65534 (here u <= 255 * 255 + 127). */
static inline uint8_t lerp(int a, int b, int c, int d) {
    int v = (a - b) * c;
    unsigned u = (unsigned)(v >= 0 ? v : -v) + 127u;
    int q = (int)((u + (u >> 8) + 1u) >> 8);
    v = (v >= 0 ? q : -q) + d;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* --- compiled form: slots resolved once per state --- */
typedef struct {
    uint8_t kind, val;
} Slot;

static Slot k_const(int v) {
    Slot r = {CC_CONST, (uint8_t)v};
    return r;
}
static Slot k_ch(int kind, int ch) {
    Slot r = {(uint8_t)kind, (uint8_t)ch};
    return r;
}

/* sources 0-5 for channel ch (3 = alpha) */
static Slot slot_src(const CcInputs *in, int m, int ch) {
    switch (m) {
        case G_CCMUX_COMBINED: return k_ch(CC_COMB, ch);
        case G_CCMUX_TEXEL0:
        case G_CCMUX_TEXEL1: return k_const(255);
        case G_CCMUX_PRIMITIVE: return k_const(in->prim[ch]);
        case G_CCMUX_SHADE: return k_ch(CC_SHADE, ch);
        case G_CCMUX_ENVIRONMENT: return k_const(in->env[ch]);
        default: return k_const(0);
    }
}

static Slot slot_rgb(const CcInputs *in, int role, int m, int ch) {
    if (role == 2) { /* c */
        if (m <= 5) return slot_src(in, m, ch);
        switch (m) {
            case G_CCMUX_COMBINED_ALPHA: return k_ch(CC_COMB, 3);
            case G_CCMUX_TEXEL0_ALPHA:
            case G_CCMUX_TEXEL1_ALPHA: return k_const(255);
            case G_CCMUX_PRIMITIVE_ALPHA: return k_const(in->prim[3]);
            case G_CCMUX_SHADE_ALPHA: return k_ch(CC_SHADE, 3);
            case G_CCMUX_ENV_ALPHA: return k_const(in->env[3]);
            case G_CCMUX_PRIM_LOD_FRAC: return k_const(in->prim_lod);
            default: return k_const(0);
        }
    }
    if (m <= 5) return slot_src(in, m, ch);
    return k_const(role != 1 && m == G_CCMUX_1 ? 255 : 0); /* a, d: 1; b: 0 */
}

static Slot slot_alpha(const CcInputs *in, int role, int m) {
    if (role == 2) {
        if (m == G_ACMUX_PRIM_LOD_FRAC) return k_const(in->prim_lod);
        return m >= 1 && m <= 5 ? slot_src(in, m, 3) : k_const(0);
    }
    if (m == G_ACMUX_1) return k_const(255);
    return m <= 5 ? slot_src(in, m, 3) : k_const(0);
}

void cc_compile(uint64_t combine, int two_cycle, const CcInputs *in, CcProg *p) {
    p->two_cycle = (uint8_t)(two_cycle != 0);
    for (int n = 0; n <= p->two_cycle; n++) {
        CcCycle k;
        unpack(combine, n, &k);
        int rgb[4] = {k.a, k.b, k.c, k.d}, alp[4] = {k.aa, k.ab, k.ac, k.ad};
        for (int ch = 0; ch < 4; ch++)
            for (int r = 0; r < 4; r++) {
                Slot sl = ch < 3 ? slot_rgb(in, r, rgb[r], ch) : slot_alpha(in, r, alp[r]);
                p->kind[n][ch][r] = sl.kind;
                p->val[n][ch][r] = sl.val;
                int cell = n * 16 + ch * 4 + r;
                p->k[cell] = sl.kind == CC_CONST ? sl.val : 0;
                p->idx[n][ch][r] = (uint8_t)(sl.kind == CC_SHADE ? sl.val : sl.kind == CC_COMB ? 4 + sl.val : 8 + cell);
            }
    }
}

/* slot register: 0-3 shade, 4-7 the first cycle's result, 8 + cell a constant of the program */
#define SRC(i) ((i) < 4 ? shade[i] : (i) < 8 ? first[(i) - 4] : p->k[(i) - 8])
void cc_run(const CcProg *p, const uint8_t shade[4], uint8_t out_rgba[4]) {
    uint8_t first[4];
    uint8_t *dst = p->two_cycle ? first : out_rgba;
    for (int ch = 0; ch < 4; ch++) {
        const uint8_t *i = p->idx[0][ch];
        dst[ch] = lerp(SRC(i[0]), SRC(i[1]), SRC(i[2]), SRC(i[3]));
    }
    if (!p->two_cycle) return;
    for (int ch = 0; ch < 4; ch++) {
        const uint8_t *i = p->idx[1][ch];
        out_rgba[ch] = lerp(SRC(i[0]), SRC(i[1]), SRC(i[2]), SRC(i[3]));
    }
}
#undef SRC

void cc_eval(uint64_t combine, int two_cycle, const CcInputs *in, uint8_t out_rgba[4]) {
    CcProg p;
    cc_compile(combine, two_cycle, in, &p);
    cc_run(&p, in->shade, out_rgba);
}

static int is_tex(int m) {
    return m == G_CCMUX_TEXEL0 || m == G_CCMUX_TEXEL1;
}

static int tex_bits(int m, int is_c) {
    if (m == G_CCMUX_TEXEL0 || (is_c && m == G_CCMUX_TEXEL0_ALPHA)) return 1;
    if (m == G_CCMUX_TEXEL1 || (is_c && m == G_CCMUX_TEXEL1_ALPHA)) return 2;
    return 0;
}

int cc_texel_mask(uint64_t combine, int two_cycle) {
    int mask = 0;
    for (int n = 0; n <= two_cycle; n++) {
        CcCycle k;
        unpack(combine, n, &k);
        mask |= tex_bits(k.a, 0) | tex_bits(k.b, 0) | tex_bits(k.c, 1) | tex_bits(k.d, 0);
        mask |= tex_bits(k.aa, 0) | tex_bits(k.ab, 0) | tex_bits(k.ac, 0) | tex_bits(k.ad, 0);
    }
    return mask;
}

int cc_color_reads_texel(uint64_t combine, int two_cycle) {
    for (int n = 0; n <= two_cycle; n++) {
        CcCycle k;
        unpack(combine, n, &k);
        if (tex_bits(k.a, 0) | tex_bits(k.b, 0) | tex_bits(k.c, 1) | tex_bits(k.d, 0)) return 1;
    }
    return 0;
}

int cc_uses_texture(uint64_t combine, int two_cycle) {
    for (int n = 0; n <= two_cycle; n++) {
        CcCycle k;
        unpack(combine, n, &k);
        if (is_tex(k.a) || is_tex(k.b) || is_tex(k.c) || is_tex(k.d) || k.c == G_CCMUX_TEXEL0_ALPHA ||
            k.c == G_CCMUX_TEXEL1_ALPHA || is_tex(k.aa) || is_tex(k.ab) || is_tex(k.ac) || is_tex(k.ad))
            return 1;
    }
    return 0;
}
