#ifndef TRI_BAKE_H
#define TRI_BAKE_H

#include "rsp_decode.h"

/* Triangles whose combiner the DS cannot express as texture * vertex color (rsp_cc.c: cc_prog_needs_bake):
 * the texel part of the combiner is applied on the CPU to the whole texture, once per state, and the result
 * is cached. mask: cc_texel_mask. NULL: not needed, not possible (two textures sampled differently, too big)
 * or out of budget/staging/VRAM; the caller then binds the plain texture. */
/* opaque: 1 the render mode ignores texel alpha (baked with alpha 255), 2 it only cuts out (1-bit alpha),
 * 0 it blends */
const GeTex *tri_bake(RspState *st, int two, int mask, int opaque);
/* for a rectangle: its vertices have one color, so the texture may hold the combiner's colors as they are; *white: it
 * does, the vertices must be white (black letters with an orange edge: PRIM black times a texel shows no orange) */
const GeTex *tri_bake_rect(RspState *st, int two, int mask, int opaque, int *white);

/* debug counters since the last take: texels baked, bakes, skipped (incompatible tiles), skipped (budget) */
void tri_bake_take(unsigned out[4]);

#endif
