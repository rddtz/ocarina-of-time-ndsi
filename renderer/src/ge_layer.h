#ifndef GE_LAYER_H
#define GE_LAYER_H

#include <stdint.h>
#include "ge_backend.h"

/* ge_nds.c: the command buffer and the vertex helpers shared with ge_layer.c */
void ge_gx1(uint32_t id, uint32_t p);
void ge_vertex_clip(uint8_t r, uint8_t g, uint8_t b, int16_t s, int16_t t, int32_t x, int32_t y, int32_t z, int32_t w);
void ge_cpu_clip(const GeVtx *v, int32_t c[4]);
int ge_clip_basis(const int32_t c0[4], const int32_t c1[4], const int32_t c2[4]);
void ge_clip_vtx(uint8_t r, uint8_t g, uint8_t b, int16_t s, int16_t t, int u, int v);
#define GX_MTX_MODE 0x10
#define GX_MTX_PUSH 0x11
#define GX_MTX_POP 0x12
#define GX_MTX_IDENTITY 0x15

/* ge_layer.c */
void ge_layer_begin_frame(void);
void ge_layer_triangle(const GeVtx *const v[3], int32_t depth);

/* ge_portal.c: an off-screen render target (the pause screen's Link preview). While ge_portal_rec, triangles
 * are kept with their clip coordinates instead of drawn; ge_portal_draw draws them where that target's
 * texture shows. */
extern int ge_portal_rec;
extern uint32_t ge_nds_texparam, ge_nds_pltt;
void ge_portal_record(const GeVtx *a, const GeVtx *b, const GeVtx *c, int cull, int alpha31, int equal);

#endif
