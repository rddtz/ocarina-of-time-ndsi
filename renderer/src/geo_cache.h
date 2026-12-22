#ifndef GEO_CACHE_H
#define GEO_CACHE_H

#include "rsp_decode.h"

/* a display-list address in segments 2-5 (scene, room, keep files: static while loaded); RAM pointers
 * (0x02xxxxxx) and segments 6-F (objects, per-frame lists) are not */
#define GEO_STATIC(w1) \
    ((((w1) >> 28) == 0xFu || ((w1) >> 24) - 3u <= 2u) && ((((w1) >> 24) & 0xFu) - 2u) <= 3u)

/* object display lists: segment 6 too */
#define OBJ_STATIC(w1) \
    ((((w1) >> 28) == 0xFu || ((w1) >> 24) - 3u <= 3u) && ((((w1) >> 24) & 0xFu) - 2u) <= 4u)

#ifdef GEO_CACHE
void geo_init(RspState *st);
void geo_backends_init(void);
void geo_invalidate_range(const void *start, uint32_t size);
const Gfx *geo_start(RspState *st, const Gfx *pc, const Gfx **stack, int *depth);
void geo_end(RspState *st, const Gfx *end_pc, const Gfx **stack, int depth);
void geo_rec_abort(void);
void geo_rec_dyn(RspState *st, uint32_t w0, uint32_t w1, const Gfx *at, const Gfx **stack, int depth);
void geo_rec_vtx(uint32_t w0, uint32_t w1);
void geo_rec_mtx(uint32_t w0, uint32_t w1);
void geo_rec_pop(void);
void geo_rec_gm(uint32_t w0, uint32_t w1);
void geo_rec_tri_done(RspState *st, const Gfx *pc, const Gfx **stack, int depth);
void geo_guard(RspState *st);
void geo_rec_rdp(uint32_t op, uint32_t w0, uint32_t w1);
void geo_rec_tri(RspState *st, uint32_t w0, uint32_t w1, const Gfx *at, const Gfx **stack, int depth);
const Gfx *geo_resume(RspState *st, const Gfx *pc, const Gfx **stack, int *depth);
void geo_rec_addr(uint32_t w1, const void *p);
void geo_rec_colors(const uint32_t *q, const GeVtx *a, const GeVtx *b, const GeVtx *c);
extern unsigned geo_stats[10];

/* obj_cache.c: display lists outside the room; geo_cache.c passes its hooks on while one is recorded (geo_rec 2) */
#ifdef OBJ_CACHE
/* where object blocks are used; with OBJ_ROOM in rooms too, instead of geo_cache.c's own blocks */
#ifdef OBJ_ROOM
#define OBJ_HERE(st) 1
#else
#define OBJ_HERE(st) (!(st)->in_room)
#endif
void obj_init(RspState *st, const GeBackend *real);
void obj_backend_init(void);
void obj_invalidate_range(uintptr_t lo, uintptr_t hi);
void obj_volatile_range(uintptr_t lo, uintptr_t hi);
const Gfx *obj_start(RspState *st, const Gfx *pc, const Gfx **stack, int *depth);
void obj_rec_abort(void);
void obj_rec_end(RspState *st);
int obj_rec_inc(RspState *st, uint32_t w0, uint32_t w1);
void obj_rec_addr(uint32_t w1, const void *p);
void obj_rec_vtx(RspState *st, uint32_t w0, uint32_t w1);
void obj_rec_gm(uint32_t w0, uint32_t w1);
void obj_rec_mtx(RspState *st, uint32_t w0, uint32_t w1);
void obj_rec_rdp(RspState *st, uint32_t op, uint32_t w0, uint32_t w1);
void obj_rec_tri(RspState *st, uint32_t w0, uint32_t w1, const Gfx *at, const Gfx **stack, int depth);
void obj_rec_tri_done(RspState *st, const Gfx *pc, const Gfx **stack, int depth);
void obj_lost(RspState *st);
void obj_lost_clear(void);
extern unsigned obj_stats[12];
#endif
#endif

#endif
