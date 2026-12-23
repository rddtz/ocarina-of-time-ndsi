/* Combiner baking for triangles. The DS draws texture * vertex color. The N64 combiner is (a - b) * c + d,
 * twice, over two texels, shade, prim and env; the vertex path (shade_vtx) evaluates it with the texels at
 * 255, which is exact only while texels enter as factors. Otherwise (moon: (PRIM - ENV) * TEXEL0 + ENV;
 * terrain: lerp(TEXEL0, TEXEL1, ENV_ALPHA) * SHADE) the texel part is evaluated here, per texel, with shade
 * white:
 *   texel' = f(texels, shade = 1) / f(texels = 1, shade = 1)      (per channel)
 * and the vertex color stays f(texels = 1, shade), so texel' * vertex = f exactly when f separates into
 * g(texels) * h(shade), which covers the combiners the game uses (the shade-dependent part is a product).
 * Two texels: a lerp of two textures by a factor is drawn in two passes by the caller; other blended
 * two-texel combiners (torch flames: a scrolling mask over the flame shape) bake both, TEXEL1 sampled at
 * its offset from TEXEL0's tile. */
#include <string.h>
#include <stdio.h>
#include "tri_bake.h"
#include "rsp_cc.h"
#include "rdp_tex.h"
#include "tex_cache.h"
#include "tex_pack.h"
#include "tex_quant.h"
#include "n64_gbi.h"

#define BAKE_MAX_TEXELS 4096u     /* 64x64 */
#define BAKE_BUDGET_TEXELS 16384u /* per frame: beyond it, the plain texture this frame */
#define TEXKEY_TRI_BAKED 0xB1     /* TexKey fmt: outside G_IM_FMT_* (rect_bake uses 0xB0) */

static uint8_t sRgba0[BAKE_MAX_TEXELS * 4], sOut[BAKE_MAX_TEXELS * 4];
static uint8_t sIdx[BAKE_MAX_TEXELS];
static uint32_t sBudgetFrame, sBudgetUsed;
static unsigned sStat[4];
unsigned tri_bake_dbg[7]; /* debug (dsi_gfx.c DSI_WORST): texels baked so far, the last bake: combine, size, address, prim, env */

/* debug: log the first N bakes (DSi game build provides dsi_print) */
extern void dsi_print(const char *s) __attribute__((weak));
#ifndef TRI_BAKE_LOG
#define TRI_BAKE_LOG 0
#endif
static int sLog = TRI_BAKE_LOG;

void tri_bake_take(unsigned out[4]) {
    for (int i = 0; i < 4; i++) out[i] = sStat[i], sStat[i] = 0;
}

/* the texture last baked per source address: a new version (prim/env animated) takes over its VRAM */
#define PREV_SLOTS 16
static struct {
    const uint8_t *addr;
    const GeTex *tex;
} sPrev[PREV_SLOTS];
static int sPrevNext;

static uint32_t fnv(uint32_t h, uint32_t v) {
    return (h ^ v) * 16777619u;
}

static uint32_t tlut_content(const TexDesc *d) {
    if (d->fmt != G_IM_FMT_CI || !d->tlut) return 0;
    if (d->tlut_hash) return d->tlut_hash; /* known from its LOADTLUT (rdp_tex.c) */
    uint32_t h = 2166136261u, n = d->siz == G_IM_SIZ_4b ? 16 : 256;
    for (uint32_t i = 0; i < n; i++) h = fnv(h, d->tlut[i]);
    return h;
}

/* texel index along one TEXEL1 axis: clamp to the tile, then mirror / wrap by the mask */
static int tile_axis(int c, int cm, int mask, int n) {
    if ((cm & G_TX_CLAMP) || !mask) c = c < 0 ? 0 : c >= n ? n - 1 : c;
    if (mask) {
        if ((cm & G_TX_MIRROR) && ((c >> mask) & 1)) c = ~c;
        c &= (1 << mask) - 1;
    }
    return c < n ? c : n - 1;
}

/* the combiner's result r for texel t, divided by its result for a white texel */
static uint32_t scaled(uint32_t r, uint32_t t, const uint32_t rcp[4]) {
    uint32_t w = 0;
    for (int c = 0; c < 4; c++) {
        /* f(1) = 0 (a constant at 0 while baking: a particle fading in): the texel as it is, rather than
         * 255, which made glow sprites opaque squares for as long as the bake stayed cached */
        uint32_t v = rcp[c] ? (((r >> (c * 8)) & 0xFF) * rcp[c]) >> 16 : (t >> (c * 8)) & 0xFF;
        w |= (v > 255 ? 255 : v) << (c * 8);
    }
    return w;
}

#ifdef BAKE_GREY
/* a color c slot that brings a texel's alpha into the color */
static int reads_alpha(int c) {
    return c == G_CCMUX_COMBINED_ALPHA || c == G_CCMUX_TEXEL0_ALPHA || c == G_CCMUX_TEXEL1_ALPHA;
}
#endif

/* a bake that should have happened did not (this frame only, e.g. staging full) */
static const GeTex *bake_fail(RspState *st) {
    st->tcache->degraded++;
    return 0;
}

const GeTex *tri_bake(RspState *st, int two, int mask, int opaque) {
    CcInputs in;
    for (int i = 0; i < 4; i++) in.prim[i] = st->prim[i], in.env[i] = st->env[i], in.shade[i] = 255;
    in.prim_lod = st->prim_lod;
    /* two texels: lerps are drawn in two passes by the caller, not baked (a blend factor that changes every
     * frame, sky day/night, would rebake every frame); blended non-lerps (flames) bake here. A first cycle
     * (TEXEL1 - TEXEL0) * k + TEXEL0 keeps one texture: dust motes, scrolling water rebake every frame */
    if (mask == 3) {
        uint32_t w1 = (uint32_t)st->combine;
        int a = (int)(st->combine >> 52) & 15, b = (int)(w1 >> 28) & 15, d = (int)(w1 >> 15) & 7;
        if (st->tp_on || opaque || (a + b == G_CCMUX_TEXEL0 + G_CCMUX_TEXEL1 && a != b && d == b) ||
            cc_two_pass_alpha(st->combine, two, &in) >= 0)
            return 0;
    }
    /* almost every state needs no bake: that answer is remembered, the combiner compiled only to bake */
    static CcMemo sNeed[512];
    int known;
    CcMemo *nm = cc_memo_slot(sNeed, 512, st->combine, two, &in, &known);
    if (known && !nm->value) return 0;
    /* a known bake is compiled only when the cache misses (the bake is usually cached already) */
    static CcProg prog;
    int need = nm->value;
    if (!known) {
        cc_compile_tex(st->combine, two, &in, &prog);
        need = cc_prog_needs_bake(&prog);
        nm->value = (int16_t)need, nm->valid = 1;
        if (!need) return 0;
    }

    int base = (mask & 1) ? st->tex_tile & 7 : (st->tex_tile + 1) & 7;
    TexDesc d0;
    if (rdp_tex_desc(&st->rdp, base, &d0)) return 0;
    if ((uint32_t)d0.width * d0.height > BAKE_MAX_TEXELS) return 0;
    const RdpTile *t0 = &st->rdp.tile[base], *t1 = &st->rdp.tile[(base + 1) & 7];
    TexDesc d1 = {0};
    int ds = 0, dt = 0; /* TEXEL1 texel = TEXEL0 texel + (ds, dt) */
    if (mask == 3) {
        if (t0->shifts != t1->shifts || t0->shiftt != t1->shiftt || rdp_tex_desc(&st->rdp, (base + 1) & 7, &d1) ||
            (uint32_t)d1.width * d1.height > BAKE_MAX_TEXELS)
            return 0;
        ds = ((int)t0->uls - (int)t1->uls) >> 2, dt = ((int)t0->ult - (int)t1->ult) >> 2;
    }

    /* everything the texels depend on */
    uint32_t h = 2166136261u;
    h = fnv(h, (uint32_t)(st->combine >> 32)), h = fnv(h, (uint32_t)st->combine), h = fnv(h, (uint32_t)two);
    /* an exact channel group bakes to the plain texel whatever the constants: only the inexact ones key it
     * (moon: color baked, alpha PRIM_A * TEXEL0 animated without rebakes) */
    uint32_t w0 = (uint32_t)(st->combine >> 32);
    int c0 = (w0 >> 15) & 31, c1 = w0 & 31; /* color c slots: PRIM_ALPHA / ENV_ALPHA bring the alphas in */
    int alpha_in = (need & 2) || c0 == G_CCMUX_PRIMITIVE_ALPHA || c0 == G_CCMUX_ENV_ALPHA ||
                   (two && (c1 == G_CCMUX_PRIMITIVE_ALPHA || c1 == G_CCMUX_ENV_ALPHA));
    for (int i = 0; i < 4; i++)
        if ((i < 3 && (need & 1)) || (i == 3 && alpha_in)) h = fnv(h, st->prim[i] | st->env[i] << 8);
    h = fnv(h, st->prim_lod), h = fnv(h, tlut_content(&d0)), h = fnv(h, (uint32_t)opaque);
    if (mask == 3) { /* the second texture and its scroll */
        h = fnv(h, (uint32_t)(uintptr_t)d1.addr), h = fnv(h, tlut_content(&d1));
        h = fnv(h, (uint32_t)d1.width << 16 | d1.height), h = fnv(h, (uint32_t)(d1.fmt << 4 | d1.siz));
        h = fnv(h, (uint32_t)(d1.cms | d1.cmt << 8 | d1.masks << 16 | d1.maskt << 24));
        h = fnv(h, (uint32_t)(ds & 0xFFFF) | (uint32_t)dt << 16);
    }
    TexKey k;
    memset(&k, 0, sizeof k);
    k.addr = d0.addr, k.tlut_hash = h | 1, k.w = d0.width, k.h = d0.height, k.line = d0.line_bytes;
    k.fmt = TEXKEY_TRI_BAKED, k.siz = (uint8_t)(d0.fmt << 4 | d0.siz);
    k.cms = d0.cms, k.cmt = d0.cmt, k.masks = d0.masks, k.maskt = d0.maskt;
    const GeTex *hit = tex_cache_find(st->tcache, &k);
    if (hit) return hit;
    if (known) cc_compile_tex(st->combine, two, &in, &prog);

    uint32_t n = (uint32_t)d0.width * d0.height;
    if (sLog > 0 && dsi_print) {
        char b[80];
        sLog--;
        snprintf(b, sizeof b, "B %06lx%08lx %d %dx%d f%d%d p%02x%02x%02x%02x e%02x%02x%02x%02x\n",
                 (unsigned long)(st->combine >> 32), (unsigned long)(uint32_t)st->combine, mask, d0.width, d0.height,
                 d0.fmt, d0.siz, st->prim[0], st->prim[1], st->prim[2], st->prim[3], st->env[0], st->env[1],
                 st->env[2], st->env[3]);
        dsi_print(b);
    }
    if (sBudgetFrame != st->tcache->frame) sBudgetFrame = st->tcache->frame, sBudgetUsed = 0;
    if (sBudgetUsed + n > BAKE_BUDGET_TEXELS) {
        sStat[3]++;
        st->tcache->degraded++;
        return 0;
    }
    if (tex_decode_rgba8888(&d0, sRgba0, BAKE_MAX_TEXELS)) return bake_fail(st);
    /* two texels: TEXEL1 decoded into sOut, the result written over TEXEL0 */
    uint8_t *out = mask == 3 ? sRgba0 : sOut;
    if (mask == 3 && tex_decode_rgba8888(&d1, sOut, BAKE_MAX_TEXELS)) return bake_fail(st);
    sBudgetUsed += n;
    tri_bake_dbg[0] += n, tri_bake_dbg[1] = (unsigned)(st->combine >> 32), tri_bake_dbg[2] = (unsigned)st->combine;
    tri_bake_dbg[3] = (unsigned)d0.width << 16 | (unsigned)d0.height | (unsigned)mask << 12, tri_bake_dbg[4] = (unsigned)(uintptr_t)d0.addr;
    memcpy(&tri_bake_dbg[5], st->prim, 4), memcpy(&tri_bake_dbg[6], st->env, 4);

    /* per channel: texel' = f(t) * 255 / f(1), as 16.16 reciprocals */
    uint32_t white = 0xFFFFFFFFu;
    uint32_t den = cc_run_tex(&prog, white, white, white);
    uint32_t rcp[4];
    for (int c = 0; c < 4; c++) {
        uint32_t dc = (den >> (c * 8)) & 0xFF;
        rcp[c] = dc ? (255u << 16) / dc + 1 : 0;
    }
#ifdef BAKE_GREY
    /* I and IA texels: color depends on the intensity only and alpha on the alpha only, so the combiner runs once
     * per value (dust and smoke: a random color per particle, 11 bakes in one frame) */
    int grey = mask != 3 && (d0.fmt == G_IM_FMT_I || d0.fmt == G_IM_FMT_IA) && !reads_alpha(c0) && !(two && reads_alpha(c1));
    static uint32_t lut[256];
    if (grey) {
        static uint8_t seen[256];
        const uint8_t *s = sRgba0;
        memset(seen, 0, sizeof seen);
        for (uint32_t i = 0; i < n; i++) seen[s[i * 4]] = seen[s[i * 4 + 3]] = 1;
        for (uint32_t v = 0; v < 256; v++)
            if (seen[v]) lut[v] = scaled(cc_run_tex(&prog, white, v * 0x01010101u, v * 0x01010101u), v * 0x01010101u, rcp);
        uint32_t *g = (uint32_t *)(void *)sOut;
        for (uint32_t i = 0; i < n; i++) g[i] = (lut[s[i * 4]] & 0x00FFFFFFu) | (lut[s[i * 4 + 3]] & 0xFF000000u);
    }
#else
    enum { grey = 0 };
#endif
    const uint32_t *s0 = (const uint32_t *)(const void *)sRgba0, *s1 = (const uint32_t *)(const void *)sOut;
    uint32_t *o = (uint32_t *)(void *)out;
    for (uint32_t i = 0; i < n; i++) {
        if (!grey) {
        uint32_t x1 = s0[i]; /* one texel read: d0 is it */
        if (mask == 3) {
            int x = (int)(i % d0.width) + ds, y = (int)(i / d0.width) + dt;
            x1 = s1[tile_axis(y, d1.cmt, d1.maskt, d1.height) * d1.width + tile_axis(x, d1.cms, d1.masks, d1.width)];
        }
        o[i] = scaled(cc_run_tex(&prog, white, s0[i], x1), s0[i], rcp);
        }
        if (opaque == 1) o[i] |= 0xFF000000u;
        else if (opaque == 2) o[i] = (o[i] & 0x00FFFFFFu) | ((o[i] >> 31) ? 0xFF000000u : 0); /* cutout */
    }

    int slot = 0;
    while (slot < PREV_SLOTS && sPrev[slot].addr != d0.addr) slot++;
    if (slot == PREV_SLOTS) {
        slot = sPrevNext, sPrevNext = (sPrevNext + 1) & (PREV_SLOTS - 1);
        sPrev[slot].addr = d0.addr, sPrev[slot].tex = 0;
    }

    TexPacked p;
    uint16_t *pal = 0;
    uint32_t pal_bytes = 0;
    /* packed in place at the staging head (tex_cache_stage(c, 0)), then reserved */
    if (tex_has_partial_alpha(out, (int)n)) {
        uint16_t qpal[32];
#ifdef BAKE_GREY
        if (grey) { /* one palette entry per 5-bit intensity: no color search */
            memset(qpal, 0, sizeof qpal);
            for (uint32_t i = 0; i < n; i++) {
                uint32_t w = o[i], l = s0[i] >> 3 & 31, a = w >> 29;
                sIdx[i] = (uint8_t)(w >> 28 ? l | a << 5 : 0);
                qpal[l] = (uint16_t)((w >> 3 & 31) | (w >> 11 & 31) << 5 | (w >> 19 & 31) << 10);
            }
        } else
#endif
        if (tex_quant_a3i5(out, d0.width, d0.height, sIdx, qpal)) return bake_fail(st);
        uint8_t *dst = tex_cache_stage(st->tcache, 0);
        if (!dst || tex_pack_indices(sIdx, d0.width, d0.height, GE_TEX_A3I5, dst,
                                     TEX_STAGE_BYTES - st->tcache->stage_used, &p))
            return bake_fail(st);
        if (!tex_cache_stage(st->tcache, p.bytes)) return bake_fail(st);
        pal_bytes = sizeof qpal;
        pal = (uint16_t *)(void *)tex_cache_stage(st->tcache, pal_bytes);
        if (!pal) return bake_fail(st);
        memcpy(pal, qpal, sizeof qpal);
        const GeTex *t = tex_cache_put(st->tcache, &k, dst, &p, pal, pal_bytes, sPrev[slot].tex);
        sPrev[slot].tex = t;
        if (!t) return bake_fail(st);
        GeTex *m = (GeTex *)t;
        m->repeat_s = !(d0.cms & G_TX_CLAMP) && d0.masks, m->repeat_t = !(d0.cmt & G_TX_CLAMP) && d0.maskt;
        m->mirror_s = (d0.cms & G_TX_MIRROR) && d0.masks, m->mirror_t = (d0.cmt & G_TX_MIRROR) && d0.maskt;
        sStat[0] += n, sStat[1]++;
        return t;
    }
    uint8_t *dst = tex_cache_stage(st->tcache, 0);
    if (!dst || tex_pack(out, d0.width, d0.height, GE_TEX_RGB5A1, dst, TEX_STAGE_BYTES - st->tcache->stage_used, &p))
        return bake_fail(st);
    if (!tex_cache_stage(st->tcache, p.bytes)) return bake_fail(st);
    const GeTex *t = tex_cache_put(st->tcache, &k, dst, &p, 0, 0, sPrev[slot].tex);
    sPrev[slot].tex = t;
    if (!t) return bake_fail(st);
    GeTex *m = (GeTex *)t;
    m->repeat_s = !(d0.cms & G_TX_CLAMP) && d0.masks, m->repeat_t = !(d0.cmt & G_TX_CLAMP) && d0.maskt;
    m->mirror_s = (d0.cms & G_TX_MIRROR) && d0.masks, m->mirror_t = (d0.cmt & G_TX_MIRROR) && d0.maskt;
    sStat[0] += n, sStat[1]++;
    return t;
}
