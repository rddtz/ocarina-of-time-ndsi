/* Texture rectangles whose combiner reads both TEXEL0 and TEXEL1 (title logo flames: an I4 mask times a
 * scrolling I8 flame). The DS has one texture per polygon, so the two are combined here, per pixel, into
 * one A5I3 texture (8 colors, 32 alpha levels) covering the rectangle. Bounded to intensity textures and
 * rectangles of at most 64x64 N64 pixels: the combiner result depends only on the two intensities, a
 * 32x32 table computed once per combiner state. */
#include <string.h>
#include "rect_bake.h"
#include "rsp_cc.h"
#include "tex_cache.h"
#include "tex_pack.h"
#include "tex_quant.h"
#include "n64_gbi.h"

#define PLANE_MAX 4096 /* texels */
#define PLANES 12
#define TEXKEY_BAKED 0xB0 /* TexKey fmt: outside G_IM_FMT_* */

/* a decoded intensity texture, 5 bits per texel; asset textures do not change, so they are kept */
typedef struct {
    const uint8_t *addr;
    uint16_t w, h, line;
    uint8_t siz;
    uint32_t last;
    uint8_t q[PLANE_MAX];
    uint8_t row_zero[64]; /* row y (y < 64) holds only 0 */
} Plane;

static Plane sPlane[PLANES];
static uint32_t sPlaneClock;

static const Plane *plane_get(const TexDesc *d) {
    Plane *old = &sPlane[0];
    sPlaneClock++;
    for (int i = 0; i < PLANES; i++) {
        Plane *p = &sPlane[i];
        if (p->addr == d->addr && p->w == d->width && p->h == d->height && p->line == d->line_bytes &&
            p->siz == d->siz) {
            p->last = sPlaneClock;
            return p;
        }
        if (p->last < old->last) old = p;
    }
    old->addr = d->addr, old->w = d->width, old->h = d->height, old->line = d->line_bytes, old->siz = d->siz;
    old->last = sPlaneClock;
    uint8_t *o = old->q;
    for (int y = 0; y < d->height; y++) {
        const uint8_t *row = d->addr + (uint32_t)y * d->line_bytes;
        for (int x = 0; x < d->width; x++) {
            uint8_t b = tex_byte(row + (d->siz == G_IM_SIZ_4b ? x / 2 : x));
            *o++ = d->siz == G_IM_SIZ_4b ? (uint8_t)((((x & 1) ? b & 15 : b >> 4) * 17) >> 3) : (uint8_t)(b >> 3);
        }
        if (y < 64) {
            int z = 1;
            for (int x = 0; x < d->width; x++) z &= o[x - d->width] == 0;
            old->row_zero[y] = (uint8_t)z;
        }
    }
    return old;
}

/* texel index along one tile axis for n samples, one every step pixels: c0 s10.5 at the first pixel, d s5.10
 * per pixel */
static void axis(int32_t c0, int32_t d, const RdpTile *t, int s_axis, int size, int n, int step, uint8_t *out) {
    int shift = s_axis ? t->shifts : t->shiftt, mask = s_axis ? t->masks : t->maskt;
    int cm = s_axis ? t->cms : t->cmt;
    int32_t ul = s_axis ? t->uls : t->ult, lr = s_axis ? t->lrs : t->lrt;
    int32_t hi = (lr - ul) >> 2;
    for (int i = 0; i < n; i++) {
        int32_t c = c0 + ((d * (i * step + step / 2)) >> 5);
        if (shift >= 1 && shift <= 10) c >>= shift;
        else if (shift >= 11) c <<= 16 - shift;
        int32_t x = (c - (ul << 3)) >> 5;
        if (cm & G_TX_CLAMP) x = x < 0 ? 0 : x > hi ? hi : x;
        if (mask) {
            int32_t m = (1 << mask) - 1;
            int mir = (cm & G_TX_MIRROR) && (x >> mask & 1);
            x &= m;
            if (mir) x = m - x;
        }
        out[i] = (uint8_t)(x < 0 ? 0 : x >= size ? size - 1 : x);
    }
}

/* combiner result by (TEXEL0, TEXEL1) intensity, 5 bits each, as A5I3 bytes and their palette */
static struct {
    int valid;
    uint64_t combine;
    uint32_t prim, env, shade;
    uint8_t lod, two, opaque;
    uint32_t gen;
    uint8_t idx[1024];
    uint16_t pal[8];
    uint8_t zero0; /* TEXEL0 = 0 gives byte 0 (transparent) for any TEXEL1 */
} sLut;

static void lut_update(const RspState *st, int two) {
    uint32_t prim = 0, env = 0, shade = 0;
    for (int i = 0; i < 4; i++)
        prim |= (uint32_t)st->prim[i] << (i * 8), env |= (uint32_t)st->env[i] << (i * 8),
            shade |= (uint32_t)st->fill[i] << (i * 8);
    uint8_t opaque = !(st->other_l & FORCE_BL); /* no blending: the alpha is no transparency */
    if (sLut.valid && sLut.combine == st->combine && sLut.prim == prim && sLut.env == env && sLut.shade == shade &&
        sLut.lod == st->prim_lod && sLut.two == two && sLut.opaque == opaque)
        return;
    sLut.valid = 1, sLut.combine = st->combine, sLut.prim = prim, sLut.env = env, sLut.shade = shade;
    sLut.lod = st->prim_lod, sLut.two = (uint8_t)two, sLut.opaque = opaque;
    sLut.gen++;
    CcInputs in;
    for (int i = 0; i < 4; i++) in.shade[i] = st->fill[i], in.prim[i] = st->prim[i], in.env[i] = st->env[i];
    in.prim_lod = st->prim_lod;
    static CcProg prog;
    static uint8_t rgba[1024 * 4];
    cc_compile_tex(st->combine, two, &in, &prog);
    for (int a = 0; a < 32; a++)
        for (int b = 0; b < 32; b++) {
            uint32_t va = (uint32_t)(a << 3 | a >> 2) * 0x01010101u, vb = (uint32_t)(b << 3 | b >> 2) * 0x01010101u;
            uint32_t o = cc_run_tex(&prog, shade, va, vb);
            if (opaque) o |= 0xFF000000u;
            memcpy(&rgba[(a * 32 + b) * 4], &o, 4);
        }
    tex_quant_pal(rgba, 1024, 8, sLut.idx, sLut.pal);
    sLut.zero0 = 1;
    for (int b = 0; b < 32; b++) sLut.zero0 &= sLut.idx[b] == 0;
}

__attribute__((target("arm"))) static void bake_rows(uint8_t *out, int pw, int nx, int ny, int flip,
                                                     const Plane *p0, const Plane *p1, const uint8_t *ax0,
                                                     const uint8_t *ay0, const uint8_t *ax1, const uint8_t *ay1) {
    const uint8_t *lut = sLut.idx;
    for (int y = 0; y < ny; y++) {
        uint8_t *o = out + y * pw;
        if (!flip) {
            if (sLut.zero0 && ay0[y] < 64 && p0->row_zero[ay0[y]]) { /* transparent whatever TEXEL1 */
                memset(o, 0, (size_t)nx);
                continue;
            }
            const uint8_t *r0 = p0->q + ay0[y] * p0->w, *r1 = p1->q + ay1[y] * p1->w;
            int x = 0;
            for (uint32_t *o4 = (uint32_t *)(void *)o; x + 4 <= nx; x += 4) /* rows are 8-byte aligned */
                *o4++ = (uint32_t)lut[r0[ax0[x]] << 5 | r1[ax1[x]]] |
                        (uint32_t)lut[r0[ax0[x + 1]] << 5 | r1[ax1[x + 1]]] << 8 |
                        (uint32_t)lut[r0[ax0[x + 2]] << 5 | r1[ax1[x + 2]]] << 16 |
                        (uint32_t)lut[r0[ax0[x + 3]] << 5 | r1[ax1[x + 3]]] << 24;
            for (; x < nx; x++) o[x] = lut[r0[ax0[x]] << 5 | r1[ax1[x]]];
        } else {
            for (int x = 0; x < nx; x++)
                o[x] = lut[p0->q[ax0[x] * p0->w + ay0[y]] << 5 | p1->q[ax1[x] * p1->w + ay1[y]]];
        }
    }
}

/* the texture last baked per TEXEL0 address: its VRAM is reused by the next version */
#define PREV_SLOTS 16
static struct {
    const uint8_t *addr;
    const GeTex *tex;
} sPrev[PREV_SLOTS];
static int sPrevNext;

static int log_size(int n) {
    int l = 0;
    while ((8 << l) < n) l++;
    return l;
}

const GeTex *rect_bake(RspState *st, int tile, int flip, int32_t s0, int32_t t0, int32_t dsdx, int32_t dtdy, int w,
                       int h, int *tw, int *th) {
    int two = (st->other_h & (3u << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
    if (w <= 0 || h <= 0 || w > 64 || h > 64 || cc_texel_mask(st->combine, two, st->prim_lod) != 3) return 0;
    int t0i = tile & 7, t1i = (tile + 1) & 7;
    const RdpTile *td0 = &st->rdp.tile[t0i], *td1 = &st->rdp.tile[t1i];
    TexDesc d0, d1;
    if (td0->fmt != G_IM_FMT_I || td1->fmt != G_IM_FMT_I) return 0;
    if (rdp_tex_desc(&st->rdp, t0i, &d0) || rdp_tex_desc(&st->rdp, t1i, &d1)) return 0;
    if ((uint32_t)d0.width * d0.height > PLANE_MAX || (uint32_t)d1.width * d1.height > PLANE_MAX) return 0;
    if ((d0.siz != G_IM_SIZ_4b && d0.siz != G_IM_SIZ_8b) || (d1.siz != G_IM_SIZ_4b && d1.siz != G_IM_SIZ_8b))
        return 0;
    lut_update(st, two);
    /* at most 32x32 texels (the DS shows a 64-pixel N64 rect over 51 pixels; the title masks are soft glows) */
    int sx = (w + 31) / 32, sy = (h + 31) / 32, nx = (w + sx - 1) / sx, ny = (h + sy - 1) / sy;
    int lw = log_size(nx), lh = log_size(ny), pw = 8 << lw;
    *tw = nx, *th = ny;

    /* everything the texels depend on */
    uint32_t hv = 2166136261u;
#define MIX(v) (hv = (hv ^ (uint32_t)(v)) * 16777619u)
    MIX((uintptr_t)d1.addr), MIX(sLut.gen), MIX(s0), MIX(t0), MIX(dsdx), MIX(dtdy), MIX(flip);
    for (int i = 0; i < 2; i++) {
        const RdpTile *t = i ? td1 : td0;
        MIX(t->uls | (uint32_t)t->ult << 16), MIX(t->lrs | (uint32_t)t->lrt << 16);
        MIX(t->shifts | t->shiftt << 4 | t->masks << 8 | t->maskt << 12 | t->cms << 16 | t->cmt << 20 | t->siz << 24);
    }
#undef MIX
    TexKey k;
    memset(&k, 0, sizeof k);
    k.addr = d0.addr, k.tlut_hash = hv | 1, k.w = (uint16_t)w, k.h = (uint16_t)h, k.fmt = TEXKEY_BAKED;
    int slot = 0;
    while (slot < PREV_SLOTS && sPrev[slot].addr != d0.addr) slot++;
    if (slot == PREV_SLOTS) {
        slot = sPrevNext, sPrevNext = (sPrevNext + 1) & (PREV_SLOTS - 1);
        sPrev[slot].addr = d0.addr, sPrev[slot].tex = 0;
    }
    const GeTex *hit = tex_cache_find(st->tcache, &k);
    if (hit) return hit;

    TexPacked p = {GE_TEX_A5I3, (uint8_t)lw, (uint8_t)lh, (uint32_t)pw * (8u << lh)};
    tex_cache_room(st->tcache);
    uint8_t *out = tex_cache_stage(st->tcache, p.bytes);
    uint16_t *pal = out ? (uint16_t *)(void *)tex_cache_stage(st->tcache, sizeof sLut.pal) : 0;
    if (!pal) return 0;
    memcpy(pal, sLut.pal, sizeof sLut.pal);
    if (nx != pw || ny != (8 << lh)) memset(out, 0, p.bytes);

    const Plane *p0 = plane_get(&d0), *p1 = plane_get(&d1);
    /* per screen pixel (x, y): s follows x and t follows y, or the reverse when flipped */
    uint8_t ax0[32], ay0[32], ax1[32], ay1[32];
    if (!flip) {
        axis(s0, dsdx, td0, 1, p0->w, nx, sx, ax0), axis(t0, dtdy, td0, 0, p0->h, ny, sy, ay0);
        axis(s0, dsdx, td1, 1, p1->w, nx, sx, ax1), axis(t0, dtdy, td1, 0, p1->h, ny, sy, ay1);
    } else { /* ax: t by x, ay: s by y */
        axis(t0, dtdy, td0, 0, p0->h, nx, sx, ax0), axis(s0, dsdx, td0, 1, p0->w, ny, sy, ay0);
        axis(t0, dtdy, td1, 0, p1->h, nx, sx, ax1), axis(s0, dsdx, td1, 1, p1->w, ny, sy, ay1);
    }
    bake_rows(out, pw, nx, ny, flip, p0, p1, ax0, ay0, ax1, ay1);
    const GeTex *t = tex_cache_put(st->tcache, &k, out, &p, pal, sizeof sLut.pal, sPrev[slot].tex);
    sPrev[slot].tex = t;
    return t;
}
