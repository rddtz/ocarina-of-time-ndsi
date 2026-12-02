/* Color combiner, reduced to what DS vertex color modulation can express. */
#include "rsp_cc.h"
#include "n64_gbi.h"
#include <string.h>

/* used per state or per baked texel (tri_bake.c, cc_analyze.c, rect_bake.c), not per vertex: main RAM (DSi .twl
 * section), the ITCM keeps cc_run_word and cc_compile */
#ifdef __NDS__
#define CC_COLD __attribute__((section(".twl.cc_cold"), noinline))
#else
#define CC_COLD
#endif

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

static int sTexRegs; /* cc_compile_tex: texels are registers, not 255 */

/* sources 0-5 for channel ch (3 = alpha) */
static Slot slot_src(const CcInputs *in, int m, int ch) {
    switch (m) {
        case G_CCMUX_COMBINED: return k_ch(CC_COMB, ch);
        case G_CCMUX_TEXEL0:
        case G_CCMUX_TEXEL1: return sTexRegs ? k_ch(m == G_CCMUX_TEXEL0 ? CC_TEX0 : CC_TEX1, ch) : k_const(255);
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
            case G_CCMUX_TEXEL1_ALPHA:
                return sTexRegs ? k_ch(m == G_CCMUX_TEXEL0_ALPHA ? CC_TEX0 : CC_TEX1, 3) : k_const(255);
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
                p->idx[n][ch][r] = (uint8_t)(sl.kind == CC_SHADE  ? sl.val
                                             : sl.kind == CC_COMB ? 4 + sl.val
                                             : sl.kind == CC_TEX0 ? 40 + sl.val
                                             : sl.kind == CC_TEX1 ? 44 + sl.val
                                                                  : 8 + cell);
            }
    }
    for (int i = 0; i < 4; i++) p->reg[4 + i] = 0; /* COMBINED in one-cycle mode */
    for (int i = 0; i < 32; i++) p->reg[8 + i] = p->k[i];
    for (int n = 0; n <= p->two_cycle; n++)
        for (int ch = 0; ch < 4; ch++) {
            const uint8_t *kd = p->kind[n][ch], *v = p->val[n][ch], *ix = p->idx[n][ch];
            for (int r = 0; r < 4; r++) p->ri[n][ch][r] = ix[r];
            p->out_k[n][ch] = 0;
            if (kd[0] == CC_CONST && kd[1] == CC_CONST && kd[2] == CC_CONST && kd[3] == CC_CONST) {
                p->op[n][ch] = CC_OP_CONST;
                p->out_k[n][ch] = lerp(v[0], v[1], v[2], v[3]);
            } else if (kd[1] == CC_CONST && !v[1] && kd[3] == CC_CONST && !v[3]) {
                /* (a - 0) * c + 0: exact as lerp, no clamp needed; x * 255 rounds back to x, x * 0 to 0 */
                if ((kd[0] == CC_CONST && !v[0]) || (kd[2] == CC_CONST && !v[2])) {
                    p->op[n][ch] = CC_OP_CONST;
                } else if (kd[2] == CC_CONST && v[2] == 255) {
                    p->op[n][ch] = CC_OP_COPY;
                } else if (kd[0] == CC_CONST && v[0] == 255) {
                    p->op[n][ch] = CC_OP_COPY;
                    p->ri[n][ch][0] = ix[2];
                } else {
                    p->op[n][ch] = CC_OP_MUL;
                }
            } else {
                p->op[n][ch] = CC_OP_LERP;
            }
        }
    /* constant cycles: a constant first cycle is preset as COMBINED, a constant last cycle is the result */
    int c0 = 1, cl = 1;
    for (int ch = 0; ch < 4; ch++) {
        c0 &= p->op[0][ch] == CC_OP_CONST;
        cl &= p->op[p->two_cycle][ch] == CC_OP_CONST;
    }
    p->first = 0;
    if (p->two_cycle && c0) {
        for (int ch = 0; ch < 4; ch++) p->reg[4 + ch] = p->out_k[0][ch];
        p->first = 1;
    }
    p->konst = (uint8_t)cl;
    p->out_word = 0;
    for (int ch = 0; ch < 4; ch++) p->out_word |= (uint32_t)p->out_k[p->two_cycle][ch] << (ch * 8);
    /* fast form: each result channel is a constant or a copy of the same shade channel, through the cycles
     * (cc_run_word gives exactly the same bytes: COPY returns the register, CONST its value) */
    p->fast = 1, p->fast_mask = 0, p->fast_or = 0;
    for (int ch = 0; ch < 4 && p->fast; ch++) {
        int n = p->two_cycle, c = ch, src = -1; /* src: shade channel, or -1 with konst value */
        unsigned kv = 0;
        for (;;) {
            unsigned op = p->op[n][c];
            if (op == CC_OP_CONST) {
                kv = p->out_k[n][c];
                break;
            }
            if (op != CC_OP_COPY) {
                p->fast = 0;
                break;
            }
            unsigned ix = p->ri[n][c][0];
            if (ix < 4) {
                src = (int)ix;
                break;
            }
            if (ix < 8 && n == 1 && !p->first) { /* COMBINED: the first cycle's channel */
                n = 0, c = (int)ix - 4;
                continue;
            }
            if (ix < 8 && p->two_cycle && !p->first) { /* the first cycle reading COMBINED: last run's value */
                p->fast = 0;
                break;
            }
            if (ix < 40) { /* a constant register: COMBINED preset or one-cycle 0, or a constant cell */
                kv = p->reg[ix];
                break;
            }
            p->fast = 0; /* a texel register */
            break;
        }
        if (!p->fast) break;
        if (src >= 0 && src != ch) p->fast = 0;
        else if (src >= 0) p->fast_mask |= 0xFFu << (ch * 8);
        else p->fast_or |= kv << (ch * 8);
    }
}

void cc_compile_tex(uint64_t combine, int two_cycle, const CcInputs *in, CcProg *p) {
    sTexRegs = 1;
    cc_compile(combine, two_cycle, in, p);
    sTexRegs = 0;
}

static inline uint32_t run_ch(const uint8_t *r, unsigned op, const uint8_t *i, unsigned k) {
    if (op == CC_OP_MUL) {
        unsigned u = (unsigned)r[i[0]] * r[i[2]] + 127u;
        return (u + (u >> 8) + 1u) >> 8;
    }
    if (op == CC_OP_CONST) return k;
    if (op == CC_OP_COPY) return r[i[0]];
    return lerp(r[i[0]], r[i[1]], r[i[2]], r[i[3]]);
}

static inline uint32_t run_cycle(const CcProg *p, int n) {
    const uint8_t *r = p->reg;
    return run_ch(r, p->op[n][0], p->ri[n][0], p->out_k[n][0]) | run_ch(r, p->op[n][1], p->ri[n][1], p->out_k[n][1]) << 8 |
           run_ch(r, p->op[n][2], p->ri[n][2], p->out_k[n][2]) << 16 |
           run_ch(r, p->op[n][3], p->ri[n][3], p->out_k[n][3]) << 24;
}

uint32_t cc_run_word(CcProg *p, uint32_t shade) {
    if (p->fast) return (shade & p->fast_mask) | p->fast_or;
    uint32_t *w = (uint32_t *)(void *)p->reg;
    w[0] = shade;
    if (!p->two_cycle) return run_cycle(p, 0);
    if (!p->first) w[1] = run_cycle(p, 0);
    return run_cycle(p, 1);
}

CC_COLD uint32_t cc_run_tex(CcProg *p, uint32_t shade, uint32_t tex0, uint32_t tex1) {
    uint32_t *w = (uint32_t *)(void *)p->reg;
    w[10] = tex0, w[11] = tex1;
    return cc_run_word(p, shade);
}

CC_COLD void cc_run(CcProg *p, const uint8_t shade[4], uint8_t out_rgba[4]) {
    uint32_t o = cc_run_word(p, (uint32_t)shade[0] | (uint32_t)shade[1] << 8 | (uint32_t)shade[2] << 16 |
                                    (uint32_t)shade[3] << 24);
    for (int ch = 0; ch < 4; ch++) out_rgba[ch] = (uint8_t)(o >> (ch * 8));
}

CC_COLD void cc_eval(uint64_t combine, int two_cycle, const CcInputs *in, uint8_t out_rgba[4]) {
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

/* a c slot that makes (a - b) * c zero whatever a and b are (cc_compile's constants): the N64 idiom
 * "TEXEL1, 0, PRIM_LOD_FRAC, COMBINED" with prim_lod 0 reads no second texture */
static int c_zero(int m, int alpha, uint8_t prim_lod) {
    if (alpha) return m == G_ACMUX_PRIM_LOD_FRAC ? !prim_lod : !(m >= 1 && m <= 5);
    if (m <= 5) return 0;
    return m == G_CCMUX_PRIM_LOD_FRAC ? !prim_lod
                                      : !(m == G_CCMUX_COMBINED_ALPHA || m == G_CCMUX_TEXEL0_ALPHA ||
                                          m == G_CCMUX_TEXEL1_ALPHA || m == G_CCMUX_PRIMITIVE_ALPHA ||
                                          m == G_CCMUX_SHADE_ALPHA || m == G_CCMUX_ENV_ALPHA);
}

int cc_texel_mask(uint64_t combine, int two_cycle, uint8_t prim_lod) {
    int mask = 0;
    for (int n = 0; n <= two_cycle; n++) {
        CcCycle k;
        unpack(combine, n, &k);
        if (!c_zero(k.c, 0, prim_lod)) mask |= tex_bits(k.a, 0) | tex_bits(k.b, 0) | tex_bits(k.c, 1);
        mask |= tex_bits(k.d, 0);
        if (!c_zero(k.ac, 1, prim_lod)) mask |= tex_bits(k.aa, 0) | tex_bits(k.ab, 0) | tex_bits(k.ac, 0);
        mask |= tex_bits(k.ad, 0);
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

CC_COLD int cc_uses_texture(uint64_t combine, int two_cycle) {
    for (int n = 0; n <= two_cycle; n++) {
        CcCycle k;
        unpack(combine, n, &k);
        if (is_tex(k.a) || is_tex(k.b) || is_tex(k.c) || is_tex(k.d) || k.c == G_CCMUX_TEXEL0_ALPHA ||
            k.c == G_CCMUX_TEXEL1_ALPHA || is_tex(k.aa) || is_tex(k.ab) || is_tex(k.ac) || is_tex(k.ad))
            return 1;
    }
    return 0;
}
