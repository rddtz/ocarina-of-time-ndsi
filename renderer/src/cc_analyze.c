/* Combiner analysis run once per state change (not per vertex): kept out of ITCM. */
#include <string.h>
#include "rsp_cc.h"

/* One cycle of one channel group is exact on the DS when the texels enter it only as a factor:
 * a texel term times something texel-free ((T - 0) * X + 0, (X - 0) * T + 0), or passed through unchanged
 * (d = T with (a - b) * c == 0). tex_in: COMBINED carries texels from the first cycle. */
static int is_texel(const CcProg *p, int n, int ch, int r, const uint8_t tex_in[4]) {
    int k = p->kind[n][ch][r];
    if (k == CC_TEX0 || k == CC_TEX1) return 1;
    return k == CC_COMB && tex_in[p->val[n][ch][r]];
}
static int is_zero(const CcProg *p, int n, int ch, int r) {
    return p->kind[n][ch][r] == CC_CONST && p->val[n][ch][r] == 0;
}

int cc_prog_needs_bake(const CcProg *p) {
    uint8_t tex[4] = {0, 0, 0, 0}; /* the previous cycle's channel depends on a texel */
    int need = 0;
    for (int n = 0; n <= p->two_cycle; n++) {
        uint8_t out[4];
        for (int ch = 0; ch < 4; ch++) {
            int ta = is_texel(p, n, ch, 0, tex), tb = is_texel(p, n, ch, 1, tex);
            int tc = is_texel(p, n, ch, 2, tex), td = is_texel(p, n, ch, 3, tex);
            int cnt = ta + tb + tc + td;
            out[ch] = (uint8_t)(cnt != 0);
            int bit = ch < 3 ? 1 : 2;
            if (cnt == 0) continue;
            if (cnt > 1) {
                need |= bit;
                continue;
            }
            if ((ta || tc) && is_zero(p, n, ch, 1) && is_zero(p, n, ch, 3)) continue;
            if (td && (is_zero(p, n, ch, 2) || (is_zero(p, n, ch, 0) && is_zero(p, n, ch, 1)) ||
                       (p->kind[n][ch][0] == p->kind[n][ch][1] && p->val[n][ch][0] == p->val[n][ch][1])))
                continue;
            need |= bit;
        }
        memcpy(tex, out, 4);
    }
    return need;
}

/* Two texels mixed by a factor, lerp(TEXEL0, TEXEL1, k) * X (terrain, sky day/night): the DS draws TEXEL0 * X,
 * then TEXEL1 * X again over it with polygon alpha k and "depth equal", so blending gives the lerp exactly.
 * Checked numerically on the compiled combiner (shade white): f(0,0) = 0, f(1,0) + f(0,1) = f(1,1), linear in
 * between, and one k for r, g, b. Returns the pass-2 alpha 0-31, or -1 when f is not of that form. */
CcMemo *cc_memo_slot(CcMemo *table, unsigned n, uint64_t combine, int two, const CcInputs *in, int *hit) {
    uint32_t prim = (uint32_t)in->prim[0] | (uint32_t)in->prim[1] << 8 | (uint32_t)in->prim[2] << 16 |
                    (uint32_t)in->prim[3] << 24;
    uint32_t env = (uint32_t)in->env[0] | (uint32_t)in->env[1] << 8 | (uint32_t)in->env[2] << 16 |
                   (uint32_t)in->env[3] << 24;
    uint32_t h = (uint32_t)combine * 0x9E3779B1u ^ (uint32_t)(combine >> 32) * 0x85EBCA77u ^ prim * 0xC2B2AE3Du ^
                 env * 0x27D4EB2Fu ^ (uint32_t)two ^ (uint32_t)in->prim_lod << 1;
    CcMemo *m = &table[(h ^ h >> 15) & (n - 1)];
    *hit = m->valid && m->combine == combine && m->prim == prim && m->env == env && m->two == (two != 0) &&
           m->lod == in->prim_lod;
    if (!*hit) m->combine = combine, m->prim = prim, m->env = env, m->two = (uint8_t)(two != 0), m->lod = in->prim_lod;
    return m;
}

static int two_pass_alpha_eval(uint64_t combine, int two, const CcInputs *in);

int cc_two_pass_alpha(uint64_t combine, int two, const CcInputs *in) {
    static CcMemo sMemo[512];
    int hit;
    CcMemo *m = cc_memo_slot(sMemo, 512, combine, two, in, &hit);
    if (!hit) m->value = (int16_t)two_pass_alpha_eval(combine, two, in), m->valid = 1;
    return m->value;
}

static int two_pass_alpha_eval(uint64_t combine, int two, const CcInputs *in) {
    static CcProg prog;
    cc_compile_tex(combine, two, in, &prog);
    const uint32_t W = 0xFFFFFFFFu, H = 0x80808080u;
    uint32_t c00 = cc_run_tex(&prog, W, 0, 0), c10 = cc_run_tex(&prog, W, W, 0);
    uint32_t c01 = cc_run_tex(&prog, W, 0, W), c11 = cc_run_tex(&prog, W, W, W);
    uint32_t chh = cc_run_tex(&prog, W, H, H), ch0 = cc_run_tex(&prog, W, H, 0);
    int kmin = 256, kmax = -1;
    for (int ch = 0; ch < 3; ch++) {
        int a = (c00 >> (ch * 8)) & 0xFF, b = (c10 >> (ch * 8)) & 0xFF, c = (c01 >> (ch * 8)) & 0xFF;
        int d = (c11 >> (ch * 8)) & 0xFF, e = (chh >> (ch * 8)) & 0xFF, f = (ch0 >> (ch * 8)) & 0xFF;
        if (a > 4 || b + c - d > 6 || d - b - c > 6) return -1;
        if (e - d * 128 / 255 > 6 || d * 128 / 255 - e > 6 || f - b * 128 / 255 > 6 || b * 128 / 255 - f > 6)
            return -1;
        if (d < 16) continue; /* a dark channel says little about k */
        int k = c * 255 / d;
        if (k < kmin) kmin = k;
        if (k > kmax) kmax = k;
    }
    if (kmax < 0 || kmax - kmin > 16) return -1;
    return ((kmin + kmax) / 2 * 31 + 127) / 255;
}

/* Alpha mux, a/b/d slots: 0 COMBINED, 1 TEXEL0, 2 TEXEL1, 3-5 PRIM/SHADE/ENV, 6 one, 7 zero; c slot: 0 LOD_FRAC,
 * 1 TEXEL0, 2 TEXEL1, 3-5 PRIM/SHADE/ENV, 6 PRIM_LOD_FRAC, 7 zero. Epona's thighs and shoulders (I8 textures,
 * TEX_EDGE render mode, combiner alpha 1) were cut wherever the texture was dark: the DS took the intensity as
 * alpha. Cycle fields as unpack() in rsp_cc.c. */
static int alpha_reads_texel(uint64_t combine, int two_cycle);

/* remembered per combine: asked at each texture change */
int cc_alpha_reads_texel(uint64_t combine, int two_cycle) {
    static struct {
        uint64_t combine;
        uint8_t two, reads, valid;
    } memo[64];
    uint32_t h = ((uint32_t)combine ^ (uint32_t)(combine >> 32) * 5u) * 2654435761u >> 26;
    __typeof__(&memo[0]) m = &memo[h];
    if (!m->valid || m->combine != combine || m->two != two_cycle)
        m->combine = combine, m->two = (uint8_t)two_cycle, m->valid = 1, m->reads = (uint8_t)alpha_reads_texel(combine, two_cycle);
    return m->reads;
}

static int alpha_reads_texel(uint64_t combine, int two_cycle) {
    uint32_t w0 = (uint32_t)(combine >> 32), w1 = (uint32_t)combine;
    int dep = 0; /* COMBINED of the first cycle carries no texel */
    for (int n = 0; n <= two_cycle; n++) {
        int a, b, c, d;
        if (n == 0) a = (w0 >> 12) & 7, c = (w0 >> 9) & 7, b = (w1 >> 12) & 7, d = (w1 >> 9) & 7;
        else a = (w1 >> 21) & 7, c = (w1 >> 18) & 7, b = (w1 >> 3) & 7, d = w1 & 7;
#define ADEP(m) ((m) == 1 || (m) == 2 ? 1 : (m) == 0 ? dep : 0)
        int prod = c != 7 && a != b ? ADEP(a) | ADEP(b) | (c == 1 || c == 2) : 0;
        dep = prod | ADEP(d);
#undef ADEP
    }
    return dep;
}
