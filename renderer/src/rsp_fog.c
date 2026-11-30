/*
 * N64 fog -> DS fog table. The RSP gives each vertex alpha = ndc_z * fm + fo (0..255) and the RDP blends
 * the fog color over the pixel by that alpha. The DS looks up a density per pixel from its depth: 32
 * table entries, entry i at depth offset + (i + 1) * (0x400 >> shift), linear in between, table[0] before
 * the offset and table[31] past the end. The z-buffer depth is linear in ndc_z, so is the N64 alpha:
 * sampling the alpha at the entry depths reproduces it.
 */
#include "rsp_fog.h"
#include "n64_gbi.h"
#include "depth_map.h"

#define FOG_D_MAX 0x7FFF /* 15-bit depth of the far plane */

int fog_poly_wants(uint32_t geometry_mode, uint32_t other_l) {
    if (!(geometry_mode & G_FOG)) return 0;
    return ((other_l >> 30) & 3) == G_BL_CLR_FOG && ((other_l >> 26) & 3) == G_BL_A_SHADE;
}

/* DS 15-bit depth <-> the depth the N64 ndc would give (depth_map.h squeezes the game's range) */
static int32_t ds_to_n64(int32_t d) {
    return 0x3FFF + (int32_t)((((int64_t)(d - 0x3FFF) << 12) + (int64_t)DEPTH_B * 0x4000) / DEPTH_A);
}
static int32_t n64_to_ds(int32_t d) {
    return 0x3FFF + (int32_t)(((int64_t)(d - 0x3FFF) * DEPTH_A - (int64_t)DEPTH_B * 0x4000) >> 12);
}

/* N64 fog alpha at DS 15-bit depth d (N64 ndc_z = (ds_to_n64(d) - 0x3FFF) / 0x4000) */
static int fog_alpha(int32_t d, int32_t fm, int32_t fo) {
    int32_t a = (((ds_to_n64(d) - 0x3FFF) * fm) >> 14) + fo;
    return a < 0 ? 0 : a > 255 ? 255 : (int)a;
}

/* depth range the ramp crosses: lo where alpha leaves 0, hi where it reaches 255 */
static void fog_range(int32_t fm, int32_t fo, int32_t *lo, int32_t *hi) {
    if (fm <= 0) { /* constant (OoT: no fog / full fog) or reversed: sample the whole range */
        *lo = 0, *hi = FOG_D_MAX;
        return;
    }
    int32_t d0 = n64_to_ds(0x3FFF - fo * 0x4000 / fm), d1 = n64_to_ds(0x3FFF + (255 - fo) * 0x4000 / fm);
    *lo = d0 < 0 ? 0 : d0 > FOG_D_MAX ? FOG_D_MAX : d0;
    *hi = d1 < *lo ? *lo : d1 > FOG_D_MAX ? FOG_D_MAX : d1;
}

void fog_build(int16_t fm, int16_t fo, const uint8_t color[4], GeFog *out) {
    out->r = color[0], out->g = color[1], out->b = color[2], out->a = color[3];
    int32_t lo, hi;
    fog_range(fm, fo, &lo, &hi);
    /* finest step whose 32 entries cover lo..hi; the offset sits one step before lo so table[0] is ~0 */
    int shift = 10, step = 1, off = 0;
    for (; shift >= 0; shift--) {
        step = 0x400 >> shift;
        off = lo - step < 0 ? 0 : lo - step;
        if (off + 32 * step >= hi) break;
    }
    if (shift < 0) shift = 0, step = 0x400, off = 0;
    out->shift = (uint8_t)shift;
    out->offset = (uint16_t)off;
    for (int i = 0; i < 32; i++) {
        int a = fog_alpha(off + (i + 1) * step, fm, fo);
        out->table[i] = (uint8_t)((a * 127 + 127) / 255);
    }
}
