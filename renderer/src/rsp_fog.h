#ifndef RSP_FOG_H
#define RSP_FOG_H

#include <stdint.h>
#include "ge_backend.h"

/* 1 if a triangle drawn with this geometry mode and render mode blends with the fog color by shade alpha
 * (G_FOG set, blender cycle 1 = G_BL_CLR_FOG * G_BL_A_SHADE, as G_RM_FOG_SHADE_A) */
int fog_poly_wants(uint32_t geometry_mode, uint32_t other_l);

/* DS fog registers for the N64 fog factor (G_MW_FOG: alpha = ndc_z * fm + fo, clamped to 0..255) and
 * fog color, for a W-buffer (15-bit depth = GE clip W >> 9); proj: the game's projection (s15.16) */
void fog_build(int16_t fm, int16_t fo, const uint8_t color[4], const int32_t proj[16], GeFog *out);

#endif
