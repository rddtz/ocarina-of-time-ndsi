#ifndef BG_RECT_H
#define BG_RECT_H

#include <stdint.h>
#include "rsp_decode.h"

/* S2DEX G_BG_COPY / G_BG_1CYC (pre-rendered room backgrounds). bg: the uObjBg; z: depth of the quads.
 * Returns 0 when the background cannot be drawn (format, size). */
int bg_rect_draw(RspState *st, const void *bg, int32_t z);

#endif
