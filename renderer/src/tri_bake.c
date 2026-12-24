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

#ifdef ARM9
#define BIG_BSS __attribute__((section(".twl_bss"))) /* DSi main RAM: the DS part (3.5 MB) is nearly full */
#else
#define BIG_BSS
#endif

static uint8_t sRgba0[BAKE_MAX_TEXELS * 4] BIG_BSS, sOut[BAKE_MAX_TEXELS * 4] BIG_BSS;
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

static int prev_slot(const uint8_t *addr) {
    int slot = 0;
    while (slot < PREV_SLOTS && sPrev[slot].addr != addr) slot++;
    if (slot == PREV_SLOTS) {
        slot = sPrevNext, sPrevNext = (sPrevNext + 1) & (PREV_SLOTS - 1);
        sPrev[slot].addr = addr, sPrev[slot].tex = 0;
    }
    return slot;
}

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
/* Two grey texels (flames, a scrolling mask over the shape: a bake per frame): the results for 32 x 32 pairs of
 * values are kept while the combiner and its constants stay, filled as they are met. sRgba0, sOut: the two
 * textures; the result goes to sRgba0. */
typedef struct {
    uint64_t combine;
    uint32_t prim, env, two_lod, age;
    uint8_t seen[1024];
    uint32_t v[1024];
    /* I8 textures: the A3I5 texel of every pair and its palette, made when the constants come a second time */
    uint32_t uses;
    int ready; /* 1: idx and pal are valid, -1: no palette fits */
    uint8_t idx[1024];
    uint16_t pal[32];
} GreyPairs;

static uint16_t sCol[1024]; /* TEXEL1's column for each of TEXEL0's */

static uint32_t grey_pair(GreyPairs *g, CcProg *prog, const uint32_t rcp[4], unsigned a, unsigned b) {
    unsigned i = (a >> 3) << 5 | b >> 3;
    if (!g->seen[i]) {
        uint32_t t0 = ((a & 0xF8) | a >> 5) * 0x01010101u, t1 = ((b & 0xF8) | b >> 5) * 0x01010101u;
        g->v[i] = scaled(cc_run_tex(prog, 0xFFFFFFFFu, t0, t1), t0, rcp);
        g->seen[i] = 1;
    }
    return g->v[i];
}

/* the results kept for the combiner and constants of st */
static GreyPairs *grey_pairs(const RspState *st, int two) {
    static GreyPairs sPairs[4] BIG_BSS;
    static uint32_t sAge;
    GreyPairs *g = &sPairs[0];
    uint32_t prim, env, two_lod = (uint32_t)(two != 0) << 8 | st->prim_lod | 1u << 9;
    memcpy(&prim, st->prim, 4), memcpy(&env, st->env, 4);
    for (int i = 0; i < 4; i++) {
        GreyPairs *p = &sPairs[i];
        if (p->combine == st->combine && p->prim == prim && p->env == env && p->two_lod == two_lod) {
            g = p;
            break;
        }
        if (p->age < g->age) g = p;
    }
    if (g->combine != st->combine || g->prim != prim || g->env != env || g->two_lod != two_lod) {
        g->combine = st->combine, g->prim = prim, g->env = env, g->two_lod = two_lod;
        memset(g->seen, 0, sizeof g->seen);
        g->uses = 0, g->ready = 0;
    }
    g->age = ++sAge;
    return g;
}

static void grey_bake2(GreyPairs *g, CcProg *prog, const uint32_t rcp[4], const TexDesc *d0, const TexDesc *d1, int ds, int dt) {
    int w = d0->width, h = d0->height, one = d0->fmt == G_IM_FMT_I && d1->fmt == G_IM_FMT_I;
    for (int x = 0; x < w; x++) sCol[x] = (uint16_t)(tile_axis(x + ds, d1->cms, d1->masks, d1->width) * 4);
    uint32_t *o = (uint32_t *)(void *)sRgba0;
    for (int y = 0; y < h; y++) {
        const uint8_t *r1 = sOut + tile_axis(y + dt, d1->cmt, d1->maskt, d1->height) * d1->width * 4;
        for (int x = 0; x < w; x++, o++) {
            const uint8_t *t1 = r1 + sCol[x];
            uint32_t t0 = *o, c = grey_pair(g, prog, rcp, t0 & 0xFF, t1[0]);
            if (!one) c = (c & 0x00FFFFFFu) | (grey_pair(g, prog, rcp, t0 >> 24, t1[3]) & 0xFF000000u);
            *o = c;
        }
    }
}

/* 32 colors for a picture whose colors lie on a line (a blend of two constants): even steps along the channel that
 * varies most. Channels without a reciprocal are left out (the vertex color has them at 0). Returns 0, or -1 when some
 * color is far from its step. */
static int line_pal(const uint8_t *px, uint32_t n, const uint32_t rcp[4], uint8_t *idx, uint16_t pal[32]) {
    static uint8_t mn[32][3], mx[32][3], at[256];
    uint8_t lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0};
    int ch = rcp[0] ? 0 : rcp[1] ? 1 : 2;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = px + i * 4;
        if (p[3] < 16) continue;
        for (int c = 0; c < 3; c++) {
            if (p[c] < lo[c]) lo[c] = p[c];
            if (p[c] > hi[c]) hi[c] = p[c];
        }
    }
    for (int c = 0; c < 3; c++)
        if (rcp[c] && hi[c] - lo[c] > hi[ch] - lo[ch]) ch = c;
    for (int v = lo[ch]; v <= hi[ch]; v++) at[v] = (uint8_t)(hi[ch] > lo[ch] ? (v - lo[ch]) * 31 / (hi[ch] - lo[ch]) : 0);
    memset(mn, 255, sizeof mn), memset(mx, 0, sizeof mx);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = px + i * 4;
        unsigned l;
        if (p[3] < 16) {
            idx[i] = 0;
            continue;
        }
        l = at[p[ch]];
        idx[i] = (uint8_t)(l | (p[3] >> 5) << 5);
        for (int c = 0; c < 3; c++) {
            if (p[c] < mn[l][c]) mn[l][c] = p[c];
            if (p[c] > mx[l][c]) mx[l][c] = p[c];
        }
    }
    memset(pal, 0, 32 * sizeof pal[0]);
    for (int l = 0; l < 32; l++) {
        if (mn[l][0] > mx[l][0]) continue; /* no texel */
        for (int c = 0; c < 3; c++) {
            if (rcp[c] && mx[l][c] - mn[l][c] > 24) return -1;
            pal[l] |= (uint16_t)(((mx[l][c] + mn[l][c]) >> 4) << (c * 5));
        }
    }
    return 0;
}

/* two I8 textures: straight to A3I5 texels in sIdx. 0: not this way (the constants are new, or no palette) */
static int grey_bake2_i8(GreyPairs *g, CcProg *prog, const uint32_t rcp[4], const TexDesc *d0, const TexDesc *d1, int ds, int dt) {
    if (++g->uses < 2 || g->ready < 0) return 0;
    if (!g->ready) {
        for (unsigned i = 0; i < 1024; i++) grey_pair(g, prog, rcp, (i >> 5) << 3, (i & 31) << 3);
        g->ready = line_pal((const uint8_t *)g->v, 1024, rcp, g->idx, g->pal) ? -1 : 1;
        if (g->ready < 0) return 0;
    }
    int w = d0->width, h = d0->height;
    uintptr_t sw = tex_swap64 ? 7 : 0;
    uint8_t *o = sIdx;
    for (int x = 0; x < w; x++) sCol[x] = (uint16_t)tile_axis(x + ds, d1->cms, d1->masks, d1->width);
    for (int y = 0; y < h; y++) {
        const uint8_t *r0 = d0->addr + y * d0->line_bytes;
        const uint8_t *r1 = d1->addr + tile_axis(y + dt, d1->cmt, d1->maskt, d1->height) * d1->line_bytes;
        for (int x = 0; x < w; x++) {
            unsigned a = *(const uint8_t *)((uintptr_t)(r0 + x) ^ sw), b = *(const uint8_t *)((uintptr_t)(r1 + sCol[x]) ^ sw);
            *o++ = g->idx[(a >> 3) << 5 | b >> 3];
        }
    }
    return 1;
}

/* the 32 colors of a grey texture: its texels hold the intensity's 5 high bits */
static void grey_pal(CcProg *prog, const uint32_t rcp[4], uint16_t pal[32]) {
    for (uint32_t l = 0; l < 32; l++) {
        uint32_t t = (l << 3 | l >> 2) * 0x01010101u, w = scaled(cc_run_tex(prog, 0xFFFFFFFFu, t, t), t, rcp);
        pal[l] = (uint16_t)((w >> 3 & 31) | (w >> 11 & 31) << 5 | (w >> 19 & 31) << 10);
    }
}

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

static int sRect; /* tri_bake_rect: 1 asked, 2 the colors are final */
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
    if (sRect && (need & 1)) sRect = 2, h = fnv(h, 1);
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
    /* per channel: texel' = f(t) * 255 / f(1), as 16.16 reciprocals */
    uint32_t white = 0xFFFFFFFFu;
    uint32_t den = cc_run_tex(&prog, white, white, white);
    uint32_t rcp[4];
    for (int c = 0; c < 4; c++) {
        uint32_t dc = (den >> (c * 8)) & 0xFF;
        rcp[c] = sRect == 2 && c < 3 ? 1u << 16 : dc ? (255u << 16) / dc + 1 : 0;
    }
#ifdef BAKE_GREY
    /* I and IA texels: color depends on the intensity only and alpha on the alpha only, so the combiner runs once
     * per value */
    int grey = (d0.fmt == G_IM_FMT_I || d0.fmt == G_IM_FMT_IA) && !reads_alpha(c0) && !(two && reads_alpha(c1));
    if (d0.width > 1024 || (mask == 3 && d1.fmt != G_IM_FMT_I && d1.fmt != G_IM_FMT_IA)) grey = 0;
    /* the same texels in another color (dust and smoke: a random one per particle): only a palette. img: all the
     * texels depend on besides the address, the color constants only through an alpha that is baked */
    uint32_t img = fnv(fnv(2166136261u, (uint32_t)opaque << 8 | (uint32_t)(need & 2)), (uint32_t)k.w << 16 | k.h);
    img = fnv(fnv(img, (uint32_t)k.line << 8 | k.siz), (uint32_t)(k.cms | k.cmt << 8 | k.masks << 16 | k.maskt << 24));
    if (need & 2) {
        img = fnv(fnv(img, (uint32_t)(st->combine >> 32)), (uint32_t)st->combine);
        img = fnv(img, (uint32_t)(st->prim[3] | st->env[3] << 8 | st->prim_lod << 16 | (two != 0) << 24));
    }
    img |= 1;
    if (grey && mask != 3 && tex_cache_has_image(st->tcache, k.addr, img)) {
        uint16_t *pal = (uint16_t *)(void *)tex_cache_stage(st->tcache, 32 * sizeof *pal);
        int s = prev_slot(k.addr);
        const GeTex *t = 0;
        if (pal) grey_pal(&prog, rcp, pal), t = tex_cache_put_pal(st->tcache, &k, img, pal, 32 * sizeof *pal, sPrev[s].tex);
        if (t) {
            sPrev[s].tex = t;
            sStat[1]++;
            return t;
        }
    }
#endif
    if (sBudgetFrame != st->tcache->frame) sBudgetFrame = st->tcache->frame, sBudgetUsed = 0;
    if (sBudgetUsed + n > BAKE_BUDGET_TEXELS) {
        sStat[3]++;
        st->tcache->degraded++;
        return 0;
    }
    /* two texels: TEXEL1 decoded into sOut, the result written over TEXEL0 */
    uint8_t *out = mask == 3 ? sRgba0 : sOut;
#ifdef BAKE_GREY
    GreyPairs *pairs = grey && mask == 3 ? grey_pairs(st, two) : 0;
    int direct = pairs && !opaque && d0.fmt == G_IM_FMT_I && d1.fmt == G_IM_FMT_I && d0.siz == G_IM_SIZ_8b &&
                 d1.siz == G_IM_SIZ_8b && d0.addr && d1.addr && grey_bake2_i8(pairs, &prog, rcp, &d0, &d1, ds, dt);
#else
    enum { direct = 0 };
#endif
    if (!direct) {
    if (tex_decode_rgba8888(&d0, sRgba0, BAKE_MAX_TEXELS)) return bake_fail(st);
    if (mask == 3 && tex_decode_rgba8888(&d1, sOut, BAKE_MAX_TEXELS)) return bake_fail(st);
    sBudgetUsed += n;
    tri_bake_dbg[0] += n, tri_bake_dbg[1] = (unsigned)(st->combine >> 32), tri_bake_dbg[2] = (unsigned)st->combine;
    tri_bake_dbg[3] = (unsigned)d0.width << 16 | (unsigned)d0.height | (unsigned)mask << 12, tri_bake_dbg[4] = (unsigned)(uintptr_t)d0.addr;
    memcpy(&tri_bake_dbg[5], st->prim, 4), memcpy(&tri_bake_dbg[6], st->env, 4);

#ifdef BAKE_GREY
    static uint32_t lut[256];
    if (grey && mask == 3) {
        grey_bake2(pairs, &prog, rcp, &d0, &d1, ds, dt);
    } else if (grey) {
        static uint8_t seen[256];
        const uint8_t *s = sRgba0;
        memset(seen, 0, sizeof seen);
        for (uint32_t i = 0; i < n; i++) seen[s[i * 4]] = seen[s[i * 4 + 3]] = 1;
        for (uint32_t v = 0; v < 256; v++)
            if (seen[v]) lut[v] = scaled(cc_run_tex(&prog, white, v * 0x01010101u, v * 0x01010101u), v * 0x01010101u, rcp);
        if (!(need & 2)) /* the texel's own alpha: a faint PRIM alpha would leave few steps of it */
            for (uint32_t v = 0; v < 256; v++) lut[v] = (lut[v] & 0x00FFFFFFu) | v << 24;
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
    }

    int slot = prev_slot(d0.addr);

    tex_cache_room(st->tcache);
    TexPacked p;
    uint16_t *pal = 0;
    uint32_t pal_bytes = 0;
    /* packed in place at the staging head (tex_cache_stage(c, 0)), then reserved */
    if (direct || tex_has_partial_alpha(out, (int)n)) {
        uint16_t qpal[32];
#ifdef BAKE_GREY
        if (direct) {
            memcpy(qpal, pairs->pal, sizeof qpal);
        } else if (grey && mask != 3) { /* one palette entry per 5-bit intensity: no color search */
            grey_pal(&prog, rcp, qpal);
            for (uint32_t i = 0; i < n; i++) sIdx[i] = (uint8_t)(out[i * 4 + 3] >> 4 ? sRgba0[i * 4] >> 3 | (out[i * 4 + 3] >> 5) << 5 : 0);
        } else if (!grey || line_pal(out, n, rcp, sIdx, qpal))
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
#ifdef BAKE_GREY
        if (grey && mask != 3) tex_cache_set_image(t, img);
#endif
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

const GeTex *tri_bake_rect(RspState *st, int two, int mask, int opaque, int *white) {
    sRect = 1;
    const GeTex *t = tri_bake(st, two, mask, opaque);
    *white = sRect == 2;
    sRect = 0;
    return t;
}
