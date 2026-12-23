/* Layered triangles (no-z layers FLAT / FAR, ge_nds.c set_depth): clipped to the view and split until W is nearly
 * constant per piece, each piece sent at the layer's W. Out of ITCM: sky boxes and 2D screens only. */
#include <nds.h>
#include "ge_nds.h"
#include "ge_layer.h"
#include "rdiv.h"

/* No-z layers (FLAT, FAR): the N64 paints these in order; the DS orders by depth only. A triangle sent with one
 * W for all its vertices (a layer) is ordered exactly but its texture turns affine, so a triangle whose W
 * varies (sky boxes: big faces, some reaching behind the camera) is first clipped to the view (W > 0 and the
 * screen) and then halved until W varies by less than LAYER_RATIO within each piece; each piece goes out on
 * the layer. Attributes are interpolated in clip space, which is linear (perspective-correct). */
typedef struct {
    int32_t c[4];
    int32_t s, t, r, g, b;
    int32_t px, py; /* X, Y scaled to the layer's W (proj), valid with pv */
    int32_t pv;
} LVtx;

#define LAYER_W_MIN 64     /* near clip, 20.12 */
#define LAYER_RATIO_N 9    /* pieces keep hi * 8 <= lo * 9: W within 12.5% */
#define LAYER_EDGE_LEVELS 4  /* halvings per original edge (at most 16 segments) */
#define LAYER_PIECES_MAX 1024 /* per frame, beyond it pieces are sent unsplit (may crack) */
static int sLayerPieces; /* layered triangle pieces this frame */
static int32_t sDepth; /* the layer's W */
unsigned ge_nds_layer_stats[3]; /* debug: pieces sent, triangles split, clipped away */

static int v_before(const LVtx *a, const LVtx *b) {
    for (int i = 0; i < 4; i++)
        if (a->c[i] != b->c[i]) return a->c[i] < b->c[i];
    return 1;
}

static void lerp_raw(const LVtx *a, const LVtx *b, int32_t da, int32_t db, LVtx *o);
/* the point where the edge crosses (da, db: signed distances): computed from the same end either way */
static void lerp_v(const LVtx *a, const LVtx *b, int32_t da, int32_t db, LVtx *o) {
    if (v_before(a, b)) lerp_raw(a, b, da, db, o);
    else lerp_raw(b, a, db, da, o);
}

static void mid_v(const LVtx *a, const LVtx *b, LVtx *o) {
    lerp_v(a, b, 1, -1, o);
}

/* the nine quotients as div64 gives them: midpoints (den +-2) shift, the rest share one reciprocal (rdiv.h) */
static void lerp_raw(const LVtx *a, const LVtx *b, int32_t da, int32_t db, LVtx *o) {
    int32_t den = (int32_t)((int64_t)da - db); /* da >= 0 > db, or the reverse; div64 took it as 32 bits */
    if (den == 2 || den == -2) {
        int64_t m = den == 2 ? da : -(int64_t)da; /* n / den == n * da / 2 with da = +-1 */
        for (int i = 0; i < 4; i++) o->c[i] = a->c[i] + (int32_t)((int64_t)(b->c[i] - a->c[i]) * m / 2);
        o->s = a->s + (int32_t)((int64_t)(b->s - a->s) * m / 2);
        o->t = a->t + (int32_t)((int64_t)(b->t - a->t) * m / 2);
        o->r = a->r + (int32_t)((int64_t)(b->r - a->r) * m / 2);
        o->g = a->g + (int32_t)((int64_t)(b->g - a->g) * m / 2);
        o->b = a->b + (int32_t)((int64_t)(b->b - a->b) * m / 2);
        o->pv = 0;
        return;
    }
    RDiv k;
    rdiv_init(&k, den);
    for (int i = 0; i < 4; i++) o->c[i] = a->c[i] + rdiv_q(&k, (int64_t)(b->c[i] - a->c[i]) * da);
    o->s = a->s + rdiv_q(&k, (int64_t)(b->s - a->s) * da);
    o->t = a->t + rdiv_q(&k, (int64_t)(b->t - a->t) * da);
    o->r = a->r + rdiv_q(&k, (int64_t)(b->r - a->r) * da);
    o->g = a->g + rdiv_q(&k, (int64_t)(b->g - a->g) * da);
    o->b = a->b + rdiv_q(&k, (int64_t)(b->b - a->b) * da);
    o->pv = 0;
}

/* inline: called per vertex and plane (a call each was 1.7% of the Hyrule Field frame) */
static inline __attribute__((always_inline)) int32_t plane_dist(const LVtx *v, int p) {
    switch (p) {
        case 0: return v->c[3] - LAYER_W_MIN;
        case 1: return v->c[3] - v->c[0];
        case 2: return v->c[3] + v->c[0];
        case 3: return v->c[3] - v->c[1];
        default: return v->c[3] + v->c[1];
    }
}

/* Sutherland-Hodgman against W >= LAYER_W_MIN and |X|, |Y| <= W; returns the vertex count */
static int clip_poly(LVtx *v, int n, LVtx *tmp) {
    for (int p = 0; p < 5 && n >= 3; p++) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            const LVtx *a = &v[i], *b = &v[(i + 1) % n];
            int32_t da = plane_dist(a, p), db = plane_dist(b, p);
            if (da >= 0) tmp[m++] = *a;
            if ((da >= 0) != (db >= 0)) lerp_v(a, b, da, db, &tmp[m++]);
        }
        for (int i = 0; i < m; i++) v[i] = tmp[i];
        n = m;
    }
    return n;
}

/* once per vertex, the pieces around it share it; X and Y share the reciprocal of W (rdiv.h: as mul_div) */
static void proj(LVtx *v) {
    if (v->pv) return;
    RDiv k;
    rdiv_init(&k, v->c[3]);
    v->px = rdiv_q(&k, (int64_t)v->c[0] * sDepth), v->py = rdiv_q(&k, (int64_t)v->c[1] * sDepth);
    v->pv = 1;
}

static void emit_layer(LVtx *v) {
    proj(v);
    ge_vertex_clip((uint8_t)v->r, (uint8_t)v->g, (uint8_t)v->b, (int16_t)v->s, (int16_t)v->t, v->px, v->py, 0, sDepth);
}

/* Pieces must meet without T-junctions (cracks show the clear color): an edge is halved by a rule of its own
 * ends only (W ratio above LAYER_RATIO, fewer than LAYER_EDGE_LEVELS halvings), at a midpoint that does not
 * depend on the direction it is walked, so the two triangles sharing it cut it at the same points. */
static int edge_split(const LVtx *a, const LVtx *b, int level) {
    int32_t lo = a->c[3] < b->c[3] ? a->c[3] : b->c[3], hi = a->c[3] < b->c[3] ? b->c[3] : a->c[3];
    return level < LAYER_EDGE_LEVELS && (int64_t)hi * 8 > (int64_t)lo * LAYER_RATIO_N;
}

static void layer_tri(LVtx *a, LVtx *b, LVtx *c, int lab, int lbc, int lca) {
    int sab = edge_split(a, b, lab), sbc = edge_split(b, c, lbc), sca = edge_split(c, a, lca);
    if ((sab || sbc || sca) && sLayerPieces < LAYER_PIECES_MAX) {
        /* the splittable edge with the largest W difference; winding kept */
        int32_t eab = sab ? (a->c[3] > b->c[3] ? a->c[3] - b->c[3] : b->c[3] - a->c[3]) : -1;
        int32_t ebc = sbc ? (b->c[3] > c->c[3] ? b->c[3] - c->c[3] : c->c[3] - b->c[3]) : -1;
        int32_t eca = sca ? (c->c[3] > a->c[3] ? c->c[3] - a->c[3] : a->c[3] - c->c[3]) : -1;
        LVtx m;
        if (eab >= ebc && eab >= eca) {
            mid_v(a, b, &m);
            layer_tri(a, &m, c, lab + 1, lab + 1, lca), layer_tri(&m, b, c, lab + 1, lbc, lab + 1);
        } else if (ebc >= eca) {
            mid_v(b, c, &m);
            layer_tri(a, b, &m, lab, lbc + 1, lbc + 1), layer_tri(a, &m, c, lbc + 1, lbc + 1, lca);
        } else {
            mid_v(c, a, &m);
            layer_tri(a, b, &m, lab, lca + 1, lca + 1), layer_tri(&m, b, c, lca + 1, lbc, lca + 1);
        }
        return;
    }
    sLayerPieces++;
    ge_nds_layer_stats[0]++;
    int32_t d = sDepth, c0[4], c1[4], c2[4];
    proj(a), proj(b), proj(c);
    c0[0] = a->px, c0[1] = a->py, c0[2] = 0, c0[3] = d;
    c1[0] = b->px, c1[1] = b->py, c1[2] = 0, c1[3] = d;
    c2[0] = c->px, c2[1] = c->py, c2[2] = 0, c2[3] = d;
    if (ge_clip_basis(c0, c1, c2)) { /* one matrix for the piece (the same clip coordinates as emit_layer) */
        ge_clip_vtx((uint8_t)a->r, (uint8_t)a->g, (uint8_t)a->b, (int16_t)a->s, (int16_t)a->t, 0, 0);
        ge_clip_vtx((uint8_t)b->r, (uint8_t)b->g, (uint8_t)b->b, (int16_t)b->s, (int16_t)b->t, 1, 0);
        ge_clip_vtx((uint8_t)c->r, (uint8_t)c->g, (uint8_t)c->b, (int16_t)c->s, (int16_t)c->t, 0, 1);
    } else {
        emit_layer(a), emit_layer(b), emit_layer(c);
    }
}

void ge_layer_triangle(const GeVtx *const v[3], int32_t depth) {
    sDepth = depth;
    static LVtx p[16], tmp[16]; /* big tables are kept off the stack (DTCM, nearly full) */
    for (int i = 0; i < 3; i++) {
        ge_cpu_clip(v[i], p[i].c);
        p[i].s = v[i]->s, p[i].t = v[i]->t, p[i].r = v[i]->r, p[i].g = v[i]->g, p[i].b = v[i]->b;
        p[i].pv = 0;
    }
    int n = 3;
    int out_any = 0, out_all = 31; /* the planes one / all three vertices are outside of */
    for (int i = 0; i < 3; i++) {
        int out = 0;
        for (int q = 0; q < 5; q++)
            if (plane_dist(&p[i], q) < 0) out |= 1 << q;
        out_any |= out, out_all &= out;
    }
    int inside = !out_any;
    /* all three outside the first plane clip_poly cuts at: it would leave nothing (and compute no crossings) */
    if (out_any & out_all & -out_any) n = 0;
    else if (!inside) n = clip_poly(p, 3, tmp);
    if (n < 3) {
        ge_nds_layer_stats[2]++;
        return;
    }
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    ge_gx1(GX_MTX_PUSH, 0);
    ge_gx1(GX_MTX_IDENTITY, 0);
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    ge_gx1(GX_MTX_PUSH, 0);
    if (n > 3 || !inside) ge_nds_layer_stats[1]++;
    for (int i = 1; i + 1 < n; i++) layer_tri(&p[0], &p[i], &p[i + 1], 0, 0, 0);
    ge_gx1(GX_MTX_POP, 1);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    ge_gx1(GX_MTX_POP, 1);
}


void ge_layer_begin_frame(void) {
    sLayerPieces = 0;
    ge_portal_rec = 0; /* a target the last frame did not leave */
}
