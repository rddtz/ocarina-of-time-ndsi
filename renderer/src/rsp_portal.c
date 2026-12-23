/* Off-screen render target (the pause screen's Link preview, ge_portal.c): the decoder side. A G_SETCIMG
 * narrower than the screen starts one: its triangles go to the backend's portal, its rects (the target's
 * clears) are dropped. Triangles textured from that image later in the frame draw the kept triangles once,
 * mapped through them. Out of ITCM: the pause screen only. */
#include "rsp_decode.h"

extern void ge_portal_begin(void) __attribute__((weak));
extern void ge_portal_end(void) __attribute__((weak));
extern void ge_portal_draw(const int32_t clip[3][4], const int32_t uv[3][2], int w, int h, int32_t d,
                           int32_t reserve, int alpha31) __attribute__((weak));
extern void ge_cpu_clip(const GeVtx *v, int32_t c[4]) __attribute__((weak));

#define SCREEN_W 320
/* the no-z overlay layers (rsp_decode.c next_layer): W 0x800 down to 0x200, one per layer */
#define DEPTH_OVL_TOP 0x800
#define DEPTH_OVL_MIN 0x200
#define PORTAL_RESERVE 128 /* layers (W units) for Link's depth in front of the preview */

void rsp_portal_cimg(RspState *st, uint32_t w0, uint32_t w1) {
#ifdef RSP_NO_PORTAL /* test switch: no Link preview (the Equipment page strips show the image memory as it is) */
    return;
#endif
    if (!ge_portal_begin || !ge_portal_draw || !ge_cpu_clip) return;
    uint32_t w = (w0 & 0xFFF) + 1;
    if (w < SCREEN_W) {
        const uint8_t *p = st->resolve(w1, st->seg);
        if (!p) return;
        st->portal_addr = p;
        st->portal_w = (uint16_t)w, st->portal_h = 0; /* the height comes with the target's viewport */
        st->portal_rec = 1, st->portal_drawn = 0;
        ge_portal_begin();
    } else if (st->portal_rec) {
        st->portal_rec = 0;
        ge_portal_end();
    }
}

int rsp_portal_hit(const RspState *st) {
    if (st->portal_rec || !st->tex_on) return 0;
    const uint8_t *a = st->rdp.loaded[st->rdp.tile[st->tex_tile & 7].tmem != 0].addr;
    return a >= st->portal_addr && a < st->portal_addr + (uint32_t)st->portal_w * st->portal_h * 2;
}

/* the first triangle textured from the target (model matrix and depth layer flushed) */
void rsp_portal_draw(RspState *st, uint32_t a, uint32_t b, uint32_t c) {
    st->portal_drawn = 1;
    int alpha31 = st->prim[3] >> 3;
    if (!alpha31 || !st->portal_w || !st->portal_h) return;
    const uint8_t *src = st->rdp.loaded[st->rdp.tile[st->tex_tile & 7].tmem != 0].addr;
    int32_t row = (int32_t)((src - st->portal_addr) / (st->portal_w * 2)); /* the strip's first image row */
    int32_t clip[3][4], uv[3][2];
    uint32_t idx[3] = {a, b, c};
    for (int i = 0; i < 3; i++) {
        const GeVtx *v = &st->vtx[idx[i]].v;
        ge_cpu_clip(v, clip[i]);
        uv[i][0] = (int32_t)v->s << 11; /* s10.5 -> 16.16 */
        uv[i][1] = ((int32_t)v->t << 11) + (row << 16);
    }
    if (st->geometry_mode & G_CULL_BACK) { /* the Equipment page folded away under the save prompt */
        float x[3], y[3], w[3];
        for (int i = 0; i < 3; i++) x[i] = (float)clip[i][0], y[i] = (float)clip[i][1], w[i] = (float)clip[i][3];
        if (x[0] * (y[1] * w[2] - y[2] * w[1]) - y[0] * (x[1] * w[2] - x[2] * w[1]) + w[0] * (x[1] * y[2] - x[2] * y[1]) < 0)
            return;
    }
    int32_t d = st->depth_sent, reserve = 0;
    if (st->depth_mode_sent == GE_DEPTH_FLAT && d <= DEPTH_OVL_TOP) {
        reserve = (d - DEPTH_OVL_MIN) / 2;
        if (reserve > PORTAL_RESERVE) reserve = PORTAL_RESERVE;
        if (reserve < 0) reserve = 0;
    }
    DSI_STAGE(31);
    ge_portal_draw(clip, uv, st->portal_w, st->portal_h, d, reserve, alpha31);
    DSI_STAGE(32);
    st->ovl_layer += reserve;
    /* the backend's polygon and texture state changed */
    st->poly_sent = -1;
    st->tex_bound_valid = 0;
    st->tex_dirty = 1;
}
