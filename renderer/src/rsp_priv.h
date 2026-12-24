#ifndef RSP_PRIV_H
#define RSP_PRIV_H

/* Decoder internals shared by rsp_decode.c (ITCM) and its main RAM parts (rsp_rect.c). */
#include "rsp_decode.h"

/* renderer timing for the stats screen: debug console builds (or -DRSP_PROF) only, thousands of clock reads a
 * frame are not free */
#if defined(DSI_DEBUG_CONSOLE) || defined(RSP_PROF) || defined(RSP_PROF_FINE)
#define PROF_BEGIN() uint32_t prof_t0 = rsp_prof_clock ? rsp_prof_clock() : 0
#define PROF_END(st, k) \
    do { \
        if (rsp_prof_clock) (st)->cnt.prof[k] += rsp_prof_clock() - prof_t0; \
    } while (0)
#else
#define PROF_BEGIN() ((void)0)
#define PROF_END(st, k) ((void)0)
#endif
/* per-triangle and per-vertex timing: a clock read costs ~75 cycles on the DSi, more than what it would
 * measure, so these scopes are timed only with -DRSP_PROF_FINE */
#ifdef RSP_PROF_FINE
#define PROF_BEGIN_F() PROF_BEGIN()
#define PROF_END_F(st, k) PROF_END(st, k)
#else
#define PROF_BEGIN_F() ((void)0)
#define PROF_END_F(st, k) ((void)0)
#endif

/* rsp_decode.c */
/* FAR layers: clip W of the first, step, count (rsp_setup.c) */
#define DEPTH_FAR_TOP 0xFF0000
#define DEPTH_FAR_STEP 0x2000
#define DEPTH_FAR_LAYERS 256
int32_t rsp_next_layer(RspState *st); /* depth of the next no-z layer (rects, 2D) */
int32_t rsp_noz_depth(RspState *st, int *mode);
/* a triangle whose vertices differ in alpha, drawn as bands of one alpha each (rsp_setup.c). rsp_fade_v: their
 * vertices, outside st->vtx; rsp_fade_src: the triangle's vertex slots (obj_cache.c: their matrix) */
void rsp_fade_tri(RspState *st, uint32_t a, uint32_t b, uint32_t c, int cull);
extern GeVtx rsp_fade_v[5];
extern uint32_t rsp_fade_src[3];
void rsp_sky_end(RspState *st);
void rsp_bind_tile(RspState *st, int tile, int want);
int rsp_bake_opaque(const RspState *st);
/* rsp_rect.c: G_FILLRECT (tile < 0), G_TEXRECT, G_TEXRECTFLIP */
void rsp_draw_rect(RspState *st, uint32_t w0, uint32_t w1, int tile, int flip, uint32_t h1, uint32_t h2);

#endif
