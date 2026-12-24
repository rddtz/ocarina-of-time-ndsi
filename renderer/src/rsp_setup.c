/* Decoder setup, run once: out of ITCM (rsp_decode.c is there and full). */
#include <string.h>
#include "rsp_decode.h"
#include "rsp_priv.h"
#include "geo_cache.h"
#ifdef SKY_DIRECT
#include "ge_nds.h"
#endif

void rsp_set_tex_cache(RspState *st, struct TexCache *c) {
    st->tcache = c;
    st->tex_dirty = 1;
    st->tex_bound_valid = 0;
}

void *rsp_resolve_simple(uint32_t w1, const uintptr_t seg[16]) {
    uintptr_t base = seg[(w1 >> 24) & 0xF];
    if (base == 0) return NULL;
    return (void *)(base + (w1 & 0x00FFFFFFu));
}

void rsp_init(RspState *st, const GeBackend *be, RspResolve resolve) {
    memset(st, 0, sizeof(*st));
    st->depth_mode_sent = -1; /* nothing sent yet */
    st->be = be;
    st->resolve = resolve;
    for (int i = 0; i < 16; i++) st->proj[i] = st->model[0][i] = (i % 5 == 0) ? 65536 : 0;
    st->model_dirty = 1;
    st->poly_sent = -1;
    st->tex_dirty = 1;
    st->shade_stamp = 1;
    st->fade_step = 32;
}

/* Depth for polygons drawn without the z-buffer (the N64 paints them in order). The DS can only order by depth,
 * and always draws translucent polygons after opaque ones, so each no-z triangle or rectangle gets a layer
 * nearer than the previous one: drawing order becomes depth order. Depth is clip W in 20.12 (W-buffer,
 * ge_backend.h). With MTX_GE_CLIP_SHIFT 4 the world spans W 0.625 (zNear 10) to 800 (zFar 12800):
 * - before any z-buffered triangle this frame (skybox, backgrounds): FAR layers from W 4080 down, each
 *   triangle scaled so its farthest vertex sits on the layer; the visible sky stays above W 800;
 * - after it (HUD, text, logos, overlays): FLAT layers from W 0.5 down to 0.125, below the near plane
 *   (W >= 512 / 4096 keeps the screen position exact to a quarter pixel);
 * - a 2D screen (menus: the last frame had no z-buffered geometry): FLAT layers over the whole range. */
#define DEPTH_FAR_TOP_SKY 0x578000 /* W 1400: after a sky at W 1440 and up (ge_nds_sky_scale) */
#define DEPTH_OVL_TOP 0x800
#define DEPTH_OVL_MIN 0x200
#define DEPTH_2D_TOP 0xFFF000
#define DEPTH_2D_STEP 0x200 /* W >= 2^20 keeps 16 bits: steps of 256 */
#define DEPTH_2D_LAYERS 0x7F00
int32_t rsp_next_layer(RspState *st) {
    if (!st->zseen || st->in_sky) {
        int k = st->sky_layer;
        if (st->zseen_prev || st->zseen) { /* zseen: a skybox after the world (flush_depth) */
            if (k < DEPTH_FAR_LAYERS - 1) st->sky_layer++;
            return (st->sky_top ? st->sky_top : DEPTH_FAR_TOP) - k * DEPTH_FAR_STEP;
        }
        if (k < DEPTH_2D_LAYERS - 1) st->sky_layer++;
        return DEPTH_2D_TOP - k * DEPTH_2D_STEP;
    }
    int32_t d = DEPTH_OVL_TOP - st->ovl_layer;
    if (d > DEPTH_OVL_MIN) st->ovl_layer++;
    return d;
}

/* the depth mode and depth of a no-z triangle (flush_depth) */
int32_t rsp_noz_depth(RspState *st, int *mode) {
#ifdef SKY_DIRECT
    if (st->in_sky == 1 && (st->zseen_prev || st->zseen)) {
        int32_t k = ge_nds_sky_scale();
        if (k) {
            if (!st->sky_top) st->sky_top = DEPTH_FAR_TOP_SKY, st->sky_layer = 0;
            *mode = GE_DEPTH_SKY;
            return k;
        }
    }
#endif
    /* a skybox is behind the world also when drawn after it: the pre-rendered rooms' skyboxes (houses, shops
     * in cutscenes) come after the room geometry (z_play.c), which only fills the N64 z-buffer. On a 2D
     * screen (file select) it stays on the 2D layers, under the menus drawn after it. */
    *mode = (st->in_sky && st->zseen) || (st->zseen_prev && !st->zseen) ? GE_DEPTH_FAR : GE_DEPTH_FLAT;
    return rsp_next_layer(st);
}

/* a skybox tag: the sky's matrices go */
void rsp_sky_end(RspState *st) {
#ifdef SKY_DIRECT
    ge_nds_sky_end();
#endif
    st->depth_mode_sent = -1;
}

#ifdef FADE_BANDS
/* The DS has one alpha per polygon, the N64 one per vertex (foam and water edges, light beams, barriers). The
 * triangle is cut where the alpha crosses multiples of st->fade_step, each piece drawn with the alpha of its middle.
 * The cuts depend on the edge only, so neighbours meet at the same points. st->fade_step 256: no cut, one alpha. */
GeVtx rsp_fade_v[5];
uint32_t rsp_fade_src[3];

static void fade_cut(const GeVtx *p, const GeVtx *q, int t, GeVtx *o) {
    int d = q->a - p->a, f;
    if (d <= 0 || t <= p->a) {
        *o = *p;
        return;
    }
    if (t >= q->a) {
        *o = *q;
        return;
    }
    f = ((t - p->a) << 12) / d;
#define MIX(m) o->m = (__typeof__(o->m))(p->m + (((q->m - p->m) * f + 2048) >> 12))
    MIX(x), MIX(y), MIX(z), MIX(s), MIX(t), MIX(r), MIX(g), MIX(b);
#undef MIX
    o->a = (uint8_t)t;
}

void rsp_fade_tri(RspState *st, uint32_t a, uint32_t b, uint32_t c, int cull) {
    const GeVtx *lo = &st->vtx[a].shaded, *mid = &st->vtx[b].shaded, *hi = &st->vtx[c].shaded, *x;
    int flip = 0;
#ifdef GEO_CACHE
    if (st->geo_rec && (st->geometry_mode & G_LIGHTING)) geo_rec_abort();
#endif
    /* by rising alpha; an odd number of swaps turns the winding */
    if (lo->a > mid->a) x = lo, lo = mid, mid = x, flip ^= 1;
    if (mid->a > hi->a) x = mid, mid = hi, hi = x, flip ^= 1;
    if (lo->a > mid->a) x = lo, lo = mid, mid = x, flip ^= 1;
    rsp_fade_src[0] = a, rsp_fade_src[1] = b, rsp_fade_src[2] = c;
    if (st->be->set_poly_fog) st->be->set_poly_fog(st->be->ctx, 0);
    for (int t0 = lo->a; t0 < hi->a;) {
        int t1 = (t0 / st->fade_step + 1) * st->fade_step, n = 0, al;
        GeVtx *v = rsp_fade_v;
        if (t1 > hi->a) t1 = hi->a;
        al = (t0 + t1) >> 4;
        if (al) {
            /* the band's corners in the order lo, mid, hi: along lo-mid-hi, back along lo-hi */
            if (t0 == lo->a) {
                v[n++] = *lo;
                if (mid->a == lo->a) v[n++] = *mid;
            } else {
                fade_cut(lo, hi, t0, &v[n++]);
                if (t0 < mid->a) fade_cut(lo, mid, t0, &v[n++]);
                else fade_cut(mid, hi, t0, &v[n++]);
            }
            if (mid->a > t0 && mid->a < t1) v[n++] = *mid;
            if (t1 == hi->a) {
                if (mid->a == hi->a) v[n++] = *mid;
                v[n++] = *hi;
            } else {
                if (t1 <= mid->a) fade_cut(lo, mid, t1, &v[n++]);
                else fade_cut(mid, hi, t1, &v[n++]);
                fade_cut(lo, hi, t1, &v[n++]);
            }
            st->be->set_poly(st->be->ctx, cull, al > 31 ? 31 : al);
            for (int i = 1; i + 1 < n; i++) {
                st->cnt.tris++;
                st->be->triangle(st->be->ctx, &v[0], &v[flip ? i + 1 : i], &v[flip ? i : i + 1]);
            }
        }
        t0 = t1;
    }
    st->poly_sent = -1, st->tri_fast = 0;
}
#endif
