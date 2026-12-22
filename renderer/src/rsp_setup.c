/* Decoder setup, run once: out of ITCM (rsp_decode.c is there and full). */
#include <string.h>
#include "rsp_decode.h"
#include "rsp_priv.h"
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
