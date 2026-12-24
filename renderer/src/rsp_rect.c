/* Rectangles (G_FILLRECT, G_TEXRECT, G_TEXRECTFLIP): out of ITCM (rsp_decode.c is there and full); a few dozen
 * a frame. */
#include <string.h>
#include <stdio.h>
#include "rsp_priv.h"
#include "rsp_cc.h"
#include "tex_cache.h"
#include "rect_bake.h"
#include "tri_bake.h"

static uint32_t cycle_type(const RspState *st) {
    return st->other_h & (3u << G_MDSFT_CYCLETYPE);
}

/* 10.2 N64 screen (320x240) -> DS pixels */
static int16_t rect_x(uint32_t v) { return (int16_t)(v * 256 / (320 * 4)); }
static int16_t rect_y(uint32_t v) { return (int16_t)(v * 192 / (240 * 4)); }

/* s10.5 rectangle coordinate -> t16 of the tile (offset, as tex_coord) */
static int16_t rect_coord(int32_t v, uint16_t ul) {
    v = (v - ((int32_t)ul << 3)) >> 1;
    return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

uint64_t rsp_dbg_combine; /* debug: state of the last rect */
uint32_t rsp_dbg_other_h;
uint8_t rsp_dbg_prim[4];

/* tile < 0: FILLRECT. halves: RDPHALF_1 and RDPHALF_2 words of a TEXRECT. */
/* debug (DSI_RECT_DUMP): report dropped rectangles */
extern int ge_nds_dump_rects __attribute__((weak));
extern void dsi_print(const char *s) __attribute__((weak));
static void rect_dropped(const RspState *st, const char *why, uint32_t a) {
    if (&ge_nds_dump_rects && ge_nds_dump_rects > 0 && dsi_print) {
        char b[64];
        ge_nds_dump_rects--;
        snprintf(b, sizeof b, "D %s %lx %06lx", why, (unsigned long)a, (unsigned long)(st->combine >> 32) & 0xFFFFFF);
        dsi_print(b);
    }
}

/* A rect textured from the captured frame (the pause background): N64 texel (s, t) of the 320x240 image is
 * DS texel (s, t) * 4 / 5 of the 256x192 capture. */
static void draw_cap_rect(RspState *st, GeRect *r, int flip, uint32_t h1, uint32_t h2, uint32_t w, uint32_t h,
                          uint32_t cyc) {
    st->cap_rects++;
    if (!st->cap_tex) return;
    int32_t s0 = (int16_t)(h1 >> 16), t0 = (int16_t)h1;
    int32_t dsdx = (int16_t)(h2 >> 16), dtdy = (int16_t)h2;
    if (cyc == G_CYC_COPY) dsdx >>= 2;
    int32_t ds_x = (dsdx * (int32_t)(flip ? h : w)) >> 7, dt_y = (dtdy * (int32_t)(flip ? w : h)) >> 7;
    int32_t s[4] = {s0, s0, s0, s0}, t[4] = {t0, t0, t0, t0};
    if (!flip) s[1] += ds_x, s[3] += ds_x, t[2] += dt_y, t[3] += dt_y;
    else s[2] += ds_x, s[3] += ds_x, t[1] += dt_y, t[3] += dt_y;
    for (int i = 0; i < 4; i++) r->s[i] = (int16_t)(s[i] * 2 / 5), r->t[i] = (int16_t)(t[i] * 2 / 5); /* s10.5 -> 12.4 */
    if (!st->tex_bound_valid || st->tex_bound != st->cap_tex) st->be->bind_texture(st->be->ctx, st->cap_tex);
    st->tex_bound = st->cap_tex, st->tex_bound_valid = 1;
    st->tex_dirty = 1;
    r->z = rsp_next_layer(st);
    st->be->rect(st->be->ctx, r);
}

void rsp_draw_rect(RspState *st, uint32_t w0, uint32_t w1, int tile, int flip, uint32_t h1, uint32_t h2) {
    if (!st->tcache || !st->be->rect || st->portal_rec) return;
    uint32_t lrx = (w0 >> 12) & 0xFFF, lry = w0 & 0xFFF, ulx = (w1 >> 12) & 0xFFF, uly = w1 & 0xFFF;
    uint32_t cyc = cycle_type(st);
    if (cyc == G_CYC_COPY || cyc == G_CYC_FILL) lrx += 4, lry += 4; /* inclusive lower-right */
    /* full-screen fills in 1/2-cycle mode end at 319 / 239 exclusive (z_kankyo.c, fades): the N64 VI crops that
     * last column/row, the 320 -> 256 mapping would leave a whole DS column uncovered */
    if (lrx >= 319 * 4 && lrx < 320 * 4) lrx = 320 * 4;
    if (lry >= 239 * 4 && lry < 240 * 4) lry = 240 * 4;
    if (lrx <= ulx || lry <= uly) {
        rect_dropped(st, "size", w1);
        return;
    }
    if (st->cimg && st->cimg == st->zimg) {
        rect_dropped(st, "zimg", w1);
        return; /* z-buffer clear: the GE clears depth itself */
    }
    /* a fill over the whole screen is the frame clear: drawn as a quad it would hide the 3D behind it */
    if (cyc == G_CYC_FILL && ulx == 0 && uly == 0 && lrx >= 320 * 4 && lry >= 240 * 4) {
        if (st->be->set_clear) st->be->set_clear(st->be->ctx, st->fill[0], st->fill[1], st->fill[2]);
        return;
    }

    GeRect r;
    memset(&r, 0, sizeof(r));
    rsp_dbg_combine = st->combine, rsp_dbg_other_h = st->other_h;
    memcpy(rsp_dbg_prim, st->prim, 4);
    r.x0 = rect_x(ulx), r.y0 = rect_y(uly), r.x1 = rect_x(lrx), r.y1 = rect_y(lry);
    uint8_t c[4] = {255, 255, 255, 255};
    int textured = 0;
    if (cyc == G_CYC_FILL) {
        for (int i = 0; i < 4; i++) c[i] = st->fill[i];
    } else if (cyc == G_CYC_COPY) {
        textured = tile >= 0; /* copy = TEXEL0 only */
    } else {
        CcInputs in;
        for (int i = 0; i < 4; i++) in.shade[i] = st->fill[i], in.prim[i] = st->prim[i], in.env[i] = st->env[i];
        in.prim_lod = st->prim_lod;
        int two = cyc == G_CYC_2CYCLE;
        cc_eval(st->combine, two, &in, c);
        textured = tile >= 0 && cc_uses_texture(st->combine, two);
        if (!(c[3] >> 3)) {
            rect_dropped(st, "alpha", (uint32_t)c[3] | (uint32_t)st->prim[3] << 8 | (uint32_t)st->prim_lod << 16);
            return;
        }
    }
    r.r = c[0], r.g = c[1], r.b = c[2], r.a = c[3];

    if (textured && st->cap_addr) {
        const uint8_t *a = st->rdp.loaded[st->rdp.tile[tile & 7].tmem != 0].addr;
        if (a >= st->cap_addr && a < st->cap_addr + st->cap_bytes) {
            draw_cap_rect(st, &r, flip, h1, h2, lrx - ulx, lry - uly, cyc);
            return;
        }
    }

    const GeTex *baked = 0;
    if (textured && cyc != G_CYC_COPY) {
        /* both texels read: combined on the CPU into one texture that already holds color and alpha */
        PROF_BEGIN();
        int pw = (int)(lrx >> 2) - (int)(ulx >> 2), ph = (int)(lry >> 2) - (int)(uly >> 2);
        int tw = 0, th = 0;
        baked = rect_bake(st, tile, flip, (int16_t)(h1 >> 16), (int16_t)h1, (int16_t)(h2 >> 16), (int16_t)h2, pw, ph,
                          &tw, &th);
        PROF_END(st, PROF_TEX);
        if (baked) {
            r.r = r.g = r.b = r.a = 255;
            for (int i = 0; i < 4; i++) r.s[i] = (int16_t)((i & 1) ? tw * 16 : 0), r.t[i] = (int16_t)((i & 2) ? th * 16 : 0);
            if (!st->tex_bound_valid || st->tex_bound != baked) st->be->bind_texture(st->be->ctx, baked);
            st->tex_bound = baked, st->tex_bound_valid = 1;
            textured = 0;
        }
    }
    /* one texel in a combiner that is no product (a lerp of two colors by the texel): baked as for triangles */
    const GeTex *one = 0;
    if (textured && cyc != G_CYC_COPY) {
        int two = cyc == G_CYC_2CYCLE, mask = cc_texel_mask(st->combine, two, st->prim_lod), white = 0;
        uint8_t keep = st->tex_tile;
        PROF_BEGIN();
        st->tex_tile = (uint8_t)(tile & 7);
        if (mask == 1 || mask == 2) one = tri_bake_rect(st, two, mask, rsp_bake_opaque(st), &white);
        st->tex_tile = keep;
        PROF_END(st, PROF_TEX);
        if (one) {
            if (mask == 2) tile = (tile + 1) & 7;
            if (white) r.r = r.g = r.b = 255;
            if (!st->tex_bound_valid || st->tex_bound != one) st->be->bind_texture(st->be->ctx, one);
            st->tex_bound = one, st->tex_bound_valid = 1;
        }
    }

    if (textured) {
        const RdpTile *td = &st->rdp.tile[tile & 7];
        int32_t s0 = (int16_t)(h1 >> 16), t0 = (int16_t)h1;
        int32_t dsdx = (int16_t)(h2 >> 16), dtdy = (int16_t)h2;
        if (cyc == G_CYC_COPY) dsdx >>= 2;
        int32_t w = (int32_t)(lrx - ulx), h = (int32_t)(lry - uly);
        int32_t ds_x = (dsdx * (flip ? h : w)) >> 7, dt_y = (dtdy * (flip ? w : h)) >> 7;
        /* corners ul, ur, ll, lr: without flip s follows x and t follows y */
        int32_t s[4] = {s0, s0, s0, s0}, t[4] = {t0, t0, t0, t0};
        if (!flip) s[1] += ds_x, s[3] += ds_x, t[2] += dt_y, t[3] += dt_y;
        else s[2] += ds_x, s[3] += ds_x, t[1] += dt_y, t[3] += dt_y;
        for (int i = 0; i < 4; i++) r.s[i] = rect_coord(s[i], td->uls), r.t[i] = rect_coord(t[i], td->ult);
    }
    if (!baked && !one) rsp_bind_tile(st, tile, textured);
    st->tex_dirty = 1; /* triangles bind their own tile again */
    r.z = rsp_next_layer(st);
    st->be->rect(st->be->ctx, &r);
}
