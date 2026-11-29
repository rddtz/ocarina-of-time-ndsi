#ifndef RSP_LIGHT_H
#define RSP_LIGHT_H

#include <stdint.h>
#include "rsp_decode.h"

/* Light directions in model space: transposed modelview (s15.16, any scale)
 * times dir/127, normalized to Q12. Same math as gfx_pc.c
 * calculate_normal_dir, in fixed point. */
void light_prepare(const RspLights *l, const int32_t mv[16], int32_t coeff[RSP_LIGHTS_MAX][3]);

/* ambient + sum(max(0, n.coeff/127) * color), saturated at 255. */
void light_vertex(const RspLights *l, const int32_t coeff[RSP_LIGHTS_MAX][3], int8_t nx, int8_t ny, int8_t nz,
                  uint8_t out_rgb[3]);

#endif
