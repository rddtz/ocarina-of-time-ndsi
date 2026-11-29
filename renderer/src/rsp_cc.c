/* Color combiner, reduced to what DS vertex color modulation can express. */
#include "rsp_cc.h"
#include "n64_gbi.h"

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

typedef struct {
    const CcInputs *in;
    const uint8_t *comb; /* COMBINED, rgba */
} CcSrc;

/* Sources 0-5, shared by every RGB and alpha slot; ch 3 is alpha. */
static int src(const CcSrc *s, int m, int ch) {
    switch (m) {
        case G_CCMUX_COMBINED: return s->comb[ch];
        case G_CCMUX_TEXEL0:
        case G_CCMUX_TEXEL1: return 255;
        case G_CCMUX_PRIMITIVE: return s->in->prim[ch];
        case G_CCMUX_SHADE: return s->in->shade[ch];
        case G_CCMUX_ENVIRONMENT: return s->in->env[ch];
        default: return 0;
    }
}

static int rgb_ad(const CcSrc *s, int m, int ch) {
    return m == G_CCMUX_1 ? 255 : m <= 5 ? src(s, m, ch) : 0;
}

static int rgb_c(const CcSrc *s, int m, int ch) {
    if (m <= 5) return src(s, m, ch);
    switch (m) {
        case G_CCMUX_COMBINED_ALPHA: return s->comb[3];
        case G_CCMUX_TEXEL0_ALPHA:
        case G_CCMUX_TEXEL1_ALPHA: return 255;
        case G_CCMUX_PRIMITIVE_ALPHA: return s->in->prim[3];
        case G_CCMUX_SHADE_ALPHA: return s->in->shade[3];
        case G_CCMUX_ENV_ALPHA: return s->in->env[3];
        case G_CCMUX_PRIM_LOD_FRAC: return s->in->prim_lod;
        default: return 0; /* LOD_FRACTION, K5, 0 */
    }
}

static int alpha_abd(const CcSrc *s, int m) {
    return m == G_ACMUX_1 ? 255 : m <= 5 ? src(s, m, 3) : 0;
}

static int alpha_c(const CcSrc *s, int m) {
    if (m == G_ACMUX_PRIM_LOD_FRAC) return s->in->prim_lod;
    return m >= 1 && m <= 5 ? src(s, m, 3) : 0;
}

static uint8_t lerp(int a, int b, int c, int d) {
    int v = (a - b) * c;
    v = (v >= 0 ? v + 127 : v - 127) / 255 + d;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static void cycle(uint64_t cm, int n, const CcSrc *s, uint8_t out[4]) {
    CcCycle k;
    unpack(cm, n, &k);
    for (int ch = 0; ch < 3; ch++) {
        int a = k.a <= 5 ? src(s, k.a, ch) : k.a == G_CCMUX_1 ? 255 : 0;
        int b = k.b <= 5 ? src(s, k.b, ch) : 0;
        out[ch] = lerp(a, b, rgb_c(s, k.c, ch), rgb_ad(s, k.d, ch));
    }
    out[3] = lerp(alpha_abd(s, k.aa), alpha_abd(s, k.ab), alpha_c(s, k.ac), alpha_abd(s, k.ad));
}

void cc_eval(uint64_t combine, int two_cycle, const CcInputs *in, uint8_t out_rgba[4]) {
    static const uint8_t zero[4] = {0, 0, 0, 0};
    uint8_t first[4];
    CcSrc s = {in, zero};
    cycle(combine, 0, &s, first);
    if (!two_cycle) {
        for (int i = 0; i < 4; i++) out_rgba[i] = first[i];
        return;
    }
    s.comb = first;
    cycle(combine, 1, &s, out_rgba);
}

static int is_tex(int m) {
    return m == G_CCMUX_TEXEL0 || m == G_CCMUX_TEXEL1;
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
