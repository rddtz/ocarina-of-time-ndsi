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
#ifdef ARM9
#include <nds.h>
#define DIV64(n, d) div64((n), (d)) /* the hardware divider: fog_build divides about 300 times */
#else
#define DIV64(n, d) ((n) / (d))
#endif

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
    int32_t w = (int32_t)(((int64_t)d << (9 + MTX_GE_CLIP_SHIFT)) >> 12); /* 15-bit d: under 2^17 */
    if (w < 1) w = 1;
    int64_t num = m->beta * 0x4000, an = num < 0 ? -num : num;
    int64_t q = an >> 30 < w ? DIV64(num, w) : num / w; /* the divider's quotient is 32-bit */
    int64_t ndc14 = (m->alpha * 0x4000 + q) >> 16; /* ndc_z * 0x4000 */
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
    /* The N64 fog is linear in ndc z, so in depth it rises steeply near the camera and flattens far away; the
     * DS table is linear in depth, 32 entries, table[0] everywhere before the first entry. The coarsest step
     * that covers lo..hi put the whole near ramp before the first entry: characters close to the camera got
     * the fog of the first entry (more than half in the intro's nightmare; dark blue Link and Zelda against the
     * N64). Candidates: that step and three finer ones (past the table's end the last entry holds), each with
     * the offset at lo or one step before; kept: the least worst error over depths spaced geometrically from
     * lo to the far end (equal weight near and far). */
    int cover = 10;
    for (; cover >= 0; cover--) {
        int32_t st = 0x400 >> cover, o = lo - st < 0 ? 0 : lo - st;
        if (o + 32 * st >= hi) break;
    }
    if (cover < 0) cover = 0;
    int32_t samp[24];
    int sa[24], ns = 0;
    {
        int32_t d = lo < 8 ? 8 : lo;
        while (ns < 24 && d <= FOG_D_MAX) {
            samp[ns] = d, sa[ns] = fog_alpha(&m, d), ns++;
            int32_t nd = d + (d >> 2);
            d = nd > d ? nd : d + 1;
        }
    }
    int best_err = 1 << 30;
    for (int sh = cover; sh <= cover + 3 && sh <= 10; sh++) {
        int32_t step = 0x400 >> sh;
        for (int k = 0; k < 2; k++) {
            int32_t off = k ? lo : lo - step;
            if (off < 0) off = 0;
            if (k && off == (lo - step < 0 ? 0 : lo - step)) continue;
            uint8_t t[32];
            for (int i = 0; i < 32; i++) t[i] = (uint8_t)((fog_alpha(&m, off + (i + 1) * step) * 127 + 127) / 255);
            int err = 0;
            for (int j = 0; j < ns && err < best_err; j++) {
                /* the DS's density at depth d (melonDS CalculateFogDensity): t[0] up to off + step, t[i] at
                 * off + (i + 1) * step, linear in between, t[31] past the end */
                int32_t d = samp[j], x = d - off - step;
                int v;
                if (x <= 0) v = t[0] * 2;
                else {
                    int32_t i = x / step, f = x - i * step;
                    v = i >= 31 ? t[31] * 2 : (t[i] * 2 * (step - f) + t[i + 1] * 2 * f) / step;
                }
                int e = v - sa[j];
                e = e < 0 ? -e : e;
                if (e > err) err = e;
            }
            if (err < best_err) {
                best_err = err;
                out->shift = (uint8_t)sh, out->offset = (uint16_t)off;
                memcpy(out->table, t, sizeof t);
            }
        }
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
