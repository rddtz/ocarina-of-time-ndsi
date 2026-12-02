#ifndef GEO_CACHE_H
#define GEO_CACHE_H

#include "rsp_decode.h"

/* a display-list address in segments 2-5 (scene, room, keep files: static while loaded); RAM pointers
 * (0x02xxxxxx) and segments 6-F (objects, per-frame lists) are not */
#define GEO_STATIC(w1) \
    ((((w1) >> 28) == 0xFu || ((w1) >> 24) - 3u <= 2u) && ((((w1) >> 24) & 0xFu) - 2u) <= 3u)

#ifdef GEO_CACHE
void geo_init(RspState *st);
void geo_backends_init(void);
void geo_invalidate_range(const void *start, uint32_t size);
const Gfx *geo_start(RspState *st, const Gfx *pc, const Gfx **stack, int *depth);
void geo_end(RspState *st, const Gfx *end_pc, const Gfx **stack, int depth);
void geo_rec_abort(void);
void geo_rec_vtx(uint32_t w0);
void geo_rec_rdp(uint32_t op, uint32_t w0, uint32_t w1);
void geo_rec_tri(RspState *st, uint32_t w0, uint32_t w1, const Gfx *at, const Gfx **stack, int depth);
const Gfx *geo_resume(RspState *st, const Gfx *pc, const Gfx **stack, int *depth);
void geo_rec_addr(uint32_t w1, const void *p);
void geo_rec_colors(const uint32_t *q, const GeVtx *a, const GeVtx *b, const GeVtx *c);
extern unsigned geo_stats[10];
#endif

#endif
