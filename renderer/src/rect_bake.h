#ifndef RECT_BAKE_H
#define RECT_BAKE_H

#include "rsp_decode.h"

/* A texture rectangle of w x h N64 pixels reading TEXEL0 (tile) and TEXEL1 (tile + 1), combined on the CPU
 * into one texture of *tw x *th texels covering the rectangle. s0, t0: s10.5; dsdx, dtdy: s5.10.
 * NULL when not applicable (other formats, too big) or out of staging/VRAM. */
const GeTex *rect_bake(RspState *st, int tile, int flip, int32_t s0, int32_t t0, int32_t dsdx, int32_t dtdy, int w,
                       int h, int *tw, int *th);

#endif
