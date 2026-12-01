/*
 * N64 fog -> DS fog table. The RSP gives each vertex alpha = ndc_z * fm + fo (0..255) and the RDP blends
 * the fog color over the pixel by that alpha. The DS looks up a density per pixel from its depth: 32
 * table entries, entry i at depth offset + (i + 1) * (0x400 >> shift), linear in between, table[0] before
 * the offset and table[31] past the end. In W-buffer mode the depth is clip W (20.12) >> 9: 15-bit d is
 * N64 clip w = d << (9 + MTX_GE_CLIP_SHIFT - 12). The N64 ndc_z is alpha + beta / w (the game's projection),
 * so the fog is sampled at the entry depths.
 */
#include "rsp_fog.h"
#include "n64_gbi.h"
#include <string.h>
#include "mtx_convert.h"

#define FOG_D_MAX 0x7FFF /* largest 15-bit depth */

int fog_poly_wants(uint32_t geometry_mode, uint32_t other_l) {
    if (!(geometry_mode & G_FOG)) return 0;
    return ((other_l >> 30) & 3) == G_BL_CLR_FOG && ((other_l >> 26) & 3) == G_BL_A_SHADE;
}

/* ndc_z = (alpha + beta / w) in s15.16, w in N64 clip units */
typedef struct {
    int64_t alpha, beta;
    int16_t fm, fo;
} FogMap;

/* proj (s15.16, row-vector order) = view * perspective: for rows 0-2, z column = alpha * w column; row 3 adds
 * beta. No perspective (w column 0 in rows 0-2): alpha = beta = 0. */
static void fog_map(const int32_t proj[16], FogMap *m) {
    int k = 0;
    for (int i = 1; i < 3; i++)
        if ((proj[i * 4 + 3] < 0 ? -proj[i * 4 + 3] : proj[i * 4 + 3]) >
            (proj[k * 4 + 3] < 0 ? -proj[k * 4 + 3] : proj[k * 4 + 3]))
            k = i;
    m->alpha = m->beta = 0;
    if (!proj[k * 4 + 3]) return;
    m->alpha = ((int64_t)proj[k * 4 + 2] << 16) / proj[k * 4 + 3];
    m->beta = proj[14] - ((m->alpha * proj[15]) >> 16);
}

/* N64 fog alpha at 15-bit W depth d */
static int fog_alpha(const FogMap *m, int32_t d) {
    int64_t w = ((int64_t)d << (9 + MTX_GE_CLIP_SHIFT)) >> 12;
    if (w < 1) w = 1;
    int64_t ndc14 = (m->alpha * 0x4000 + m->beta * 0x4000 / w) >> 16; /* ndc_z * 0x4000 */
    int64_t a = ((ndc14 * m->fm) >> 14) + m->fo;
    return a < 0 ? 0 : a > 255 ? 255 : (int)a;
}

/* first depth whose alpha exceeds a (alpha grows with depth), FOG_D_MAX + 1 if none */
static int32_t fog_find(const FogMap *m, int a) {
    int32_t lo = 0, hi = FOG_D_MAX + 1;
    while (lo < hi) {
        int32_t mid = (lo + hi) / 2;
        if (fog_alpha(m, mid) > a) hi = mid;
        else lo = mid + 1;
    }
    return lo;
}

/* depth range the ramp crosses: lo where alpha leaves 0, hi where it reaches 255 */
static void fog_range(const FogMap *m, int32_t *lo, int32_t *hi) {
    if (fog_alpha(m, 0) > fog_alpha(m, FOG_D_MAX)) { /* reversed: sample the whole range */
        *lo = 0, *hi = FOG_D_MAX;
        return;
    }
    int32_t d0 = fog_find(m, 0), d1 = fog_find(m, 254);
    *lo = d0 > FOG_D_MAX ? FOG_D_MAX : d0;
    *hi = d1 < *lo ? *lo : d1 > FOG_D_MAX ? FOG_D_MAX : d1;
}

void fog_build(int16_t fm, int16_t fo, const uint8_t color[4], const int32_t proj[16], GeFog *out) {
    out->r = color[0], out->g = color[1], out->b = color[2], out->a = color[3];
    FogMap m;
    fog_map(proj, &m);
    m.fm = fm, m.fo = fo;
    /* the table only changes with the fog factor and the depth range (not with the camera): reuse the last one */
    static FogMap s_key;
    static GeFog s_last;
    static int s_valid;
    if (s_valid && m.alpha == s_key.alpha && m.beta == s_key.beta && fm == s_key.fm && fo == s_key.fo) {
        out->shift = s_last.shift, out->offset = s_last.offset;
        memcpy(out->table, s_last.table, sizeof out->table);
        return;
    }
    int32_t lo, hi;
    fog_range(&m, &lo, &hi);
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
        int a = fog_alpha(&m, off + (i + 1) * step);
        out->table[i] = (uint8_t)((a * 127 + 127) / 255);
    }
    s_last = *out;
    s_key = m;
    s_valid = 1;
}

#ifdef RSP_PICK_X
/* debug probe: the N64 fog alpha at 15-bit depth d, and the alpha the DS table built by fog_build gives there */
void fog_debug(int16_t fm, int16_t fo, const uint8_t color[4], const int32_t proj[16], int32_t d, int *n64, int *ds) {
    FogMap m;
    GeFog f;
    fog_map(proj, &m);
    m.fm = fm, m.fo = fo;
    *n64 = fog_alpha(&m, d);
    fog_build(fm, fo, color, proj, &f);
    int32_t step = 0x400 >> f.shift, i = d <= f.offset ? -1 : (d - f.offset) / step;
    /* DS: below the offset table[0]; entry i at offset + (i + 1) * step, linear in between */
    *ds = i < 0 ? f.table[0] * 2 : i >= 31 ? f.table[31] * 2 : f.table[i] * 2;
}
#endif
