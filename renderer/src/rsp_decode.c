/*
 * F3DEX2 display-list decoder. Keeps the RSP state the game relies on and
 * hands final triangles to a GeBackend. No libnds and no float here.
 */
#include <string.h>
#include <stdio.h>
#include "rsp_decode.h"
#include "tri_bake.h"
#include "mtx_convert.h"
#include "rsp_light.h"
#include "rsp_cc.h"
#include "tex_cache.h"
#include "tex_pack.h"
#include "rsp_fog.h"
#include "rect_bake.h"
#include "bg_rect.h"

#define OPCODE(w0) ((uint8_t)((w0) >> 24))

uint32_t (*rsp_prof_clock)(void);
static int rsp_run_inner(RspState *st, const Gfx *dl);
/* renderer timing for the stats screen: debug console builds (or -DRSP_PROF) only, thousands of clock reads a
 * frame are not free */
#if defined(DSI_DEBUG_CONSOLE) || defined(RSP_PROF) || defined(RSP_PROF_FINE)
#define PROF_BEGIN() uint32_t prof_t0 = rsp_prof_clock ? rsp_prof_clock() : 0
#define PROF_END(st, k) \
    do { \
        if (rsp_prof_clock) (st)->cnt.prof[k] += rsp_prof_clock() - prof_t0; \
    } while (0)
#else
#define PROF_BEGIN() ((void)0)
#define PROF_END(st, k) ((void)0)
#endif
/* per-triangle and per-vertex timing: a clock read costs ~75 cycles on the DSi, more than what it would
 * measure, so these scopes are timed only with -DRSP_PROF_FINE */
#ifdef RSP_PROF_FINE
#define PROF_BEGIN_F() PROF_BEGIN()
#define PROF_END_F(st, k) PROF_END(st, k)
#else
#define PROF_BEGIN_F() ((void)0)
#define PROF_END_F(st, k) ((void)0)
#endif

/* DSi game build: segment addresses carry 0xF in the top nibble (tools/mkvrom.py); RAM pointers
 * (0x02xxxxxx, ITCM 0x01FF8000) are used as they are. Untagged 0x0Yxxxxxx is still a segment
 * address, as in hand-built display lists. Mirrors game/port/include/segmented_address.h. */
void *rsp_resolve_dsi(uint32_t w1, const uintptr_t seg[16]) {
    int is_ram = w1 >= 0x01FF8000u && w1 < 0x03000000u;
    if (w1 >= 0xF0000000u || (w1 >= 0x01000000u && w1 < 0x10000000u && !is_ram)) {
        uintptr_t base = seg[(w1 >> 24) & 0xF];
        if (base == 0) return NULL;
        return (void *)(base + (w1 & 0x00FFFFFFu));
    }
    if (w1 >= 0x80000000u) return (void *)(uintptr_t)(w1 & 0x1FFFFFFFu);
    return w1 ? (void *)(uintptr_t)w1 : NULL;
}

void rsp_set_tex_cache(RspState *st, struct TexCache *c) {
    st->tcache = c;
    st->tex_dirty = 1;
    st->tex_bound_valid = 0;
}

void *rsp_resolve_simple(uint32_t w1, const uintptr_t seg[16]) {
    uintptr_t base = seg[(w1 >> 24) & 0xF];
    if (base == 0) return NULL;
    return (void *)(base + (w1 & 0x00FFFFFFu));
}

void rsp_init(RspState *st, const GeBackend *be, RspResolve resolve) {
    memset(st, 0, sizeof(*st));
    st->depth_mode_sent = -1; /* nothing sent yet */
    st->be = be;
    st->resolve = resolve;
    for (int i = 0; i < 16; i++) st->proj[i] = st->model[0][i] = (i % 5 == 0) ? 65536 : 0;
    st->model_dirty = 1;
    st->poly_sent = -1;
    st->tex_dirty = 1;
    st->shade_stamp = 1;
}

static void *resolve(RspState *st, uint32_t w1) {
    void *p = st->resolve(w1, st->seg);
    if (!p) st->cnt.bad_addr++;
    return p;
}

static void unknown(RspState *st, uint8_t op) {
    st->cnt.unknown_ops++;
    st->cnt.unknown_seen[op >> 3] |= (uint8_t)(1u << (op & 7));
}

static void load_vertices(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t n = (w0 >> 12) & 0xFF;
    uint32_t end = (w0 >> 1) & 0x7F;
    if (n > end || end > RSP_VTX_MAX) {
        st->cnt.tris_oob++;
        return;
    }
    const Vtx *src = resolve(st, w1);
    if (!src) return;
    int lighting = (st->geometry_mode & G_LIGHTING) != 0;
    if (lighting && st->lights_dirty) {
        light_prepare(&st->lights, st->model[st->model_top], st->light_coeff);
        st->lights_dirty = 0;
    }
    st->cnt.vtx_loaded += n;
    RspVtx *d = &st->vtx[end - n];
    uint32_t last_n = 0xFFFFFFFFu; /* lit: the normal of the vertex before, whose color is last_rgb */
    uint8_t last_rgb[3] = {0, 0, 0};
    for (uint32_t i = 0; i < n; i++, d++) {
        const Vtx_t *s = &src[i].v;
        d->stamp = 0;
        d->v.x = s->ob[0];
        d->v.y = s->ob[1];
        d->v.z = s->ob[2];
        d->v.s = s->tc[0];
        d->v.t = s->tc[1];
        uint8_t r = s->cn[0], g = s->cn[1], b = s->cn[2];
        d->v.a = s->cn[3];
        d->nx = (int8_t)r;
        d->ny = (int8_t)g;
        d->nz = (int8_t)b;
        if (lighting) {
            /* neighbouring vertices often share a normal: the same color */
            uint32_t nw = (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16;
            if (nw != last_n) {
                light_vertex(&st->lights, st->light_coeff, (int8_t)r, (int8_t)g, (int8_t)b, last_rgb);
                last_n = nw;
            }
            r = last_rgb[0], g = last_rgb[1], b = last_rgb[2];
        }
        d->v.r = r, d->v.g = g, d->v.b = b;
    }
}

static int cull_mode(uint32_t gm) {
    switch (gm & G_CULL_BOTH) {
        case G_CULL_FRONT: return GE_CULL_FRONT;
        case G_CULL_BACK: return GE_CULL_BACK;
        default: return GE_CULL_NONE;
    }
}

static void flush_model(RspState *st) {
    if (st->model_dirty) {
        int32_t m[16];
        mtx_ge_model(st->model[st->model_top], m);
        st->be->load_modelview(st->be->ctx, m);
        st->model_dirty = 0;
    }
}

static void flush_poly(RspState *st, int alpha31, int fog) {
    int poly = cull_mode(st->geometry_mode) | alpha31 << 2 | fog << 7;
    if (poly != st->poly_sent) {
        if (st->be->set_poly_fog) st->be->set_poly_fog(st->be->ctx, fog);
        st->be->set_poly(st->be->ctx, poly & 3, alpha31);
        st->poly_sent = poly;
    }
}

/* Depth for polygons drawn without the z-buffer (the N64 paints them in order). The DS can only order by depth,
 * and always draws translucent polygons after opaque ones, so each no-z triangle or rectangle gets a layer
 * nearer than the previous one: drawing order becomes depth order. Depth is clip W in 20.12 (W-buffer,
 * ge_backend.h). With MTX_GE_CLIP_SHIFT 4 the world spans W 0.625 (zNear 10) to 800 (zFar 12800):
 * - before any z-buffered triangle this frame (skybox, backgrounds): FAR layers from W 4080 down, each
 *   triangle scaled so its farthest vertex sits on the layer; the visible sky stays above W 800;
 * - after it (HUD, text, logos, overlays): FLAT layers from W 0.5 down to 0.125, below the near plane
 *   (W >= 512 / 4096 keeps the screen position exact to a quarter pixel);
 * - a 2D screen (menus: the last frame had no z-buffered geometry): FLAT layers over the whole range. */
#define DEPTH_FAR_TOP 0xFF0000
#define DEPTH_FAR_STEP 0x2000
#define DEPTH_FAR_LAYERS 256
#define DEPTH_OVL_TOP 0x800
#define DEPTH_OVL_MIN 0x200
#define DEPTH_2D_TOP 0xFFF000
#define DEPTH_2D_STEP 0x200 /* W >= 2^20 keeps 16 bits: steps of 256 */
#define DEPTH_2D_LAYERS 0x7F00
static int32_t next_layer(RspState *st) {
    if (!st->zseen || st->in_sky) {
        int k = st->sky_layer;
        if (st->zseen_prev || st->zseen) { /* zseen: a skybox after the world (flush_depth) */
            if (k < DEPTH_FAR_LAYERS - 1) st->sky_layer++;
            return DEPTH_FAR_TOP - k * DEPTH_FAR_STEP;
        }
        if (k < DEPTH_2D_LAYERS - 1) st->sky_layer++;
        return DEPTH_2D_TOP - k * DEPTH_2D_STEP;
    }
    int32_t d = DEPTH_OVL_TOP - st->ovl_layer;
    if (d > DEPTH_OVL_MIN) st->ovl_layer++;
    return d;
}

/* N64 decals (ZMODE_DEC: shadows, ground and wall marks) pass the z test when coplanar with what is under them;
 * the DS test is "less" (and "equal" needs nearly the same depth, which differently tessellated polygons do not
 * have): the backend pulls them toward the camera (GE_DEPTH_DECAL). */
static void flush_depth(RspState *st) {
    if (!st->be->set_depth) return;
    int noz = st->tcache && (!(st->geometry_mode & G_ZBUFFER) || !(st->other_l & Z_CMP)); /* game only */
    int mode = GE_DEPTH_GAME;
    int32_t d = 0;
    if (noz) {
        /* a skybox is behind the world also when drawn after it: the pre-rendered rooms' skyboxes (houses, shops
         * in cutscenes) come after the room geometry (z_play.c), which only fills the N64 z-buffer. On a 2D
         * screen (file select) it stays on the 2D layers, under the menus drawn after it. */
        mode = (st->in_sky && st->zseen) || (st->zseen_prev && !st->zseen) ? GE_DEPTH_FAR : GE_DEPTH_FLAT;
        d = next_layer(st);
    } else {
        st->zseen = 1;
        if (st->tcache && (st->other_l & ZMODE_DEC) == ZMODE_DEC) mode = GE_DEPTH_DECAL;
    }
#ifdef RSP_SEG6_ONTOP /* debug: segment 6 geometry drawn as an overlay layer (on top of everything) */
    { extern int rsp_seg6_now; if (rsp_seg6_now) mode = GE_DEPTH_FLAT, d = 0x800; }
#endif
    if (mode == st->depth_mode_sent && d == st->depth_sent) return;
    st->be->set_depth(st->be->ctx, mode, d);
    st->depth_mode_sent = mode, st->depth_sent = d;
}

/* DS fog for this triangle: z-buffered geometry with a fog render mode only (no-z draws sit on depth layers:
 * sky, HUD, text). The DS has one fog setting per frame: the first fogged triangle's. */
static int flush_fog(RspState *st) {
    if (!st->be->set_fog || !fog_poly_wants(st->geometry_mode, st->other_l)) return 0;
    if (!(st->geometry_mode & G_ZBUFFER) || !(st->other_l & Z_CMP)) return 0;
    if (!st->fog_sent) {
        GeFog f;
        fog_build(st->fog_fm, st->fog_fo, st->fog_color, st->proj, &f);
        st->be->set_fog(st->be->ctx, &f);
        st->fog_sent = 1;
    }
    return 1;
}

static uint32_t cycle_type(const RspState *st);
static int two_cycle(const RspState *st) {
    return (st->other_h & (3u << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
}


/* The texel alpha shows only through an alpha compare, coverage times alpha (TEX_EDGE), or a blender that
 * weights by the combiner alpha (A_IN) in the cycle that produces the pixel. Opaque modes (AA_ZB_OPA_SURF:
 * alpha = coverage; OPA_SURF: CLR_IN * 0 + CLR_IN * 1) ignore it, while the DS always applies texture alpha:
 * such textures load with alpha 255. */
static int blend_uses_alpha(const RspState *st) {
    uint32_t l = st->other_l;
    if (!(l & FORCE_BL)) return 0;
    int m1b = two_cycle(st) ? (l >> 24) & 3 : (l >> 26) & 3;
    return m1b == 0; /* G_BL_A_IN */
}
static int texel_alpha_used(const RspState *st) {
    uint32_t l = st->other_l;
    if (!((l & 3) || (l & CVG_X_ALPHA) || blend_uses_alpha(st))) return 0;
    /* and the combiner alpha reads a texel (remembered per combine: the call leaves ITCM) */
    static uint64_t sKey = ~0ull;
    static int sReads;
    uint64_t key = st->combine | (uint64_t)two_cycle(st) << 63;
    if (key != sKey) sKey = key, sReads = cc_alpha_reads_texel(st->combine, two_cycle(st));
    return sReads;
}

/* how a texture for this render mode treats texel alpha (TexDesc opaque, alpha_cut, alpha_only) */
static void tex_alpha_mode(const RspState *st, TexDesc *d) {
    d->opaque = !texel_alpha_used(st);
    d->alpha_cut = !d->opaque && !blend_uses_alpha(st);
    d->alpha_only = !cc_color_reads_texel(st->combine, two_cycle(st));
}

static void bind_tile(RspState *st, int tile, int want) {
    const GeTex *t = 0;
    st->tex_missing = 0;
    if (want) {
        TexDesc d;
        if (!rdp_tex_desc(&st->rdp, tile, &d)) {
            tex_alpha_mode(st, &d);
            t = tex_cache_get(st->tcache, &d);
            /* not loaded (staging or VRAM full this frame): the triangles wait for it rather than show
             * untextured (shadows as solid black) */
            st->tex_missing = !t;
        }
    }
    /* the DS multiplies texture color into the vertex color: a texture the combiner reads for alpha only
     * (fonts, window frames: color = PRIM, alpha = TEXEL0 * PRIM) must look white */
    if (t && t->format == GE_TEX_A5I3 && (st->other_h & (3u << G_MDSFT_CYCLETYPE)) != G_CYC_COPY &&
        !cc_color_reads_texel(st->combine, two_cycle(st))) {
        st->tex_white = *t;
        st->tex_white.pal_off = GE_PAL_A5I3_WHITE;
        t = &st->tex_white;
        st->tex_bound_valid = 0; /* contents may differ from the last white binding */
    }
    if (!st->tex_bound_valid || t != st->tex_bound) {
        st->be->bind_texture(st->be->ctx, t);
        st->tex_bound = t;
        st->tex_bound_valid = 1;
    }
}

/* log2 of a tile's texel size in s/t units: shift 1-10 enlarges texels, 11-15 shrinks them */
static int tile_scale(const RdpTile *t) {
    int s = t->shifts <= 10 ? t->shifts : t->shifts - 16, u = t->shiftt <= 10 ? t->shiftt : t->shiftt - 16;
    return s + u;
}

/* The DS has one texture per polygon: TEXEL0's tile, or tile + 1 when only TEXEL1 is read. When both are
 * read, the one with the smaller texels: a coarse TEXEL0 blended with a fine TEXEL1 (Hyrule Field ground:
 * shift 3 against shift 15) would otherwise show as big blocks of color. */
static int draw_tile(const RspState *st, int mask) {
    int t0 = st->tex_tile & 7, t1 = (t0 + 1) & 7;
    if (st->tp_on) return st->tp_on == 2 ? t1 : t0; /* 1: two passes, 2: TEXEL1 alone, 3: TEXEL0 alone */
    if (!(mask & 2)) return t0;
    if (!(mask & 1)) return t1;
    return tile_scale(&st->rdp.tile[t1]) < tile_scale(&st->rdp.tile[t0]) ? t1 : t0;
}

unsigned rsp_tp_stats[3]; /* debug: two-pass triangles, one-texel states, rejected states */
extern void dsi_print(const char *s) __attribute__((weak));
/* see cc_two_pass_alpha: opaque surfaces only (the second pass's alpha is the factor) */
static int two_pass_alpha(RspState *st, int two) {
    if (blend_uses_alpha(st) || cycle_type(st) == G_CYC_COPY) return -1;
    CcInputs in;
    for (int i = 0; i < 4; i++) in.prim[i] = st->prim[i], in.env[i] = st->env[i], in.shade[i] = 255;
    in.prim_lod = st->prim_lod;
    return cc_two_pass_alpha(st->combine, two, &in);
}

static void flush_tex(RspState *st) {
    if (!st->tex_dirty) return;
    st->tex_dirty = 0;
    st->tex_missing = 0;
    PROF_BEGIN();
    int two = two_cycle(st);
    int mask = st->tex_on ? cc_texel_mask(st->combine, two, st->prim_lod) : 0;
    st->tp_on = 0;
    if (mask == 3) {
        int k = two_pass_alpha(st, two);
        if (k < 0) {
            rsp_tp_stats[2]++;
#ifdef RSP_TP_LOG
            static int sLogged;
            static uint64_t sSeen[RSP_TP_LOG];
            int dup = 0;
            for (int i = 0; i < sLogged; i++) dup |= sSeen[i] == st->combine;
            if (!dup && sLogged < RSP_TP_LOG && dsi_print) {
                char b[48];
                sSeen[sLogged++] = st->combine;
                snprintf(b, sizeof b, "T %06lx%08lx %d bl%d\n", (unsigned long)(st->combine >> 32),
                         (unsigned long)(uint32_t)st->combine, two, !!(st->other_l & FORCE_BL));
                dsi_print(b);
            }
#endif
        }
        if (k == 31) st->tp_on = 2;                /* all TEXEL1 */
        else if (k > 0) st->tp_on = 1, st->tp_alpha = (uint8_t)k;
        else if (k == 0) st->tp_on = 3;            /* all TEXEL0 */
        if (st->tp_on) st->shade_stamp++;          /* texture coordinates follow the pass-1 tile */
        if (st->tp_on > 1) rsp_tp_stats[1]++;
        if (st->tp_on == 1) {
            TexDesc d;
            int t1 = (st->tex_tile + 1) & 7;
            st->tp_tex1 = 0;
            if (!rdp_tex_desc(&st->rdp, t1, &d)) tex_alpha_mode(st, &d), st->tp_tex1 = tex_cache_get(st->tcache, &d);
            if (!st->tp_tex1) st->tp_on = 3;
        }
    }
    st->draw_tile = (uint8_t)draw_tile(st, mask);
    const GeTex *baked = mask && cycle_type(st) != G_CYC_COPY ? tri_bake(st, two, mask, !texel_alpha_used(st) ? 1 : !blend_uses_alpha(st) ? 2 : 0) : 0;
    st->tex_baked = baked != 0;
    if (baked) {
        st->draw_tile = (uint8_t)((mask & 1) ? st->tex_tile & 7 : (st->tex_tile + 1) & 7);
        if (!st->tex_bound_valid || st->tex_bound != baked) st->be->bind_texture(st->be->ctx, baked);
        st->tex_bound = baked, st->tex_bound_valid = 1;
    } else {
        bind_tile(st, st->draw_tile, mask != 0);
        st->tp_tex0 = st->tex_bound;
    }
    PROF_END(st, PROF_TEX);
}

/* N64 s10.5 texture coordinate -> DS t16 (12.4 texels) for one axis of the render tile. */
static int16_t tex_coord(int16_t tc, uint16_t scale, uint8_t shift, uint16_t ul) {
    int32_t s = ((int32_t)tc * scale) >> 16;
    if (shift >= 1 && shift <= 10) s >>= shift;
    else if (shift >= 11) s <<= 16 - shift;
    s -= (int32_t)ul << 3;
    s >>= 1;
    return (int16_t)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
}

static inline uint32_t rgba_word(const uint8_t c[4]) {
    return (uint32_t)c[0] | (uint32_t)c[1] << 8 | (uint32_t)c[2] << 16 | (uint32_t)c[3] << 24;
}

/* compiled combiners by their inputs: the same few states (combine, prim, env) come back every frame, a copy is
 * cheaper than cc_compile. Direct-mapped, in main RAM. */
#define PROG_CACHE 64
static struct {
    uint64_t combine;
    uint32_t prim, env;
    uint8_t two, lod, valid;
    CcProg prog;
} sProgCache[PROG_CACHE];

static void shade_vtx(RspState *st, const GeVtx *src, int two, GeVtx *out) {
    if (st->prog_stamp != st->shade_stamp) { /* the combiner only changes with its own inputs */
        uint32_t prim = rgba_word(st->prim), env = rgba_word(st->env);
        if (!st->prog_valid || st->prog_combine != st->combine || st->prog_two != two || st->prog_prim != prim ||
            st->prog_env != env || st->prog_lod != st->prim_lod) {
            uint32_t hk = (uint32_t)st->combine * 2654435761u ^ (uint32_t)(st->combine >> 32) ^ prim * 0x9E3779B1u ^
                          env * 0x85EBCA6Bu ^ ((uint32_t)st->prim_lod << 8 | (uint32_t)two);
            __typeof__(&sProgCache[0]) e = &sProgCache[(hk ^ hk >> 16) & (PROG_CACHE - 1)];
            if (e->valid && e->combine == st->combine && e->prim == prim && e->env == env && e->two == two &&
                e->lod == st->prim_lod) {
                st->prog = e->prog;
            } else {
                CcInputs in;
                for (int i = 0; i < 4; i++) in.prim[i] = st->prim[i], in.env[i] = st->env[i];
                in.prim_lod = st->prim_lod;
                cc_compile(st->combine, two, &in, &st->prog);
                st->cnt.prog_compiles++;
                e->combine = st->combine, e->prim = prim, e->env = env, e->two = (uint8_t)two;
                e->lod = st->prim_lod, e->valid = 1, e->prog = st->prog;
            }
            st->prog_combine = st->combine, st->prog_two = (uint8_t)two, st->prog_lod = st->prim_lod;
            st->prog_prim = prim, st->prog_env = env;
            st->prog_valid = 1;
        }
        st->prog_stamp = st->shade_stamp;
        st->draw_tile = (uint8_t)draw_tile(st, st->tex_on ? cc_texel_mask(st->combine, two, st->prim_lod) : 0);
    }
    const RdpTile *tile = &st->rdp.tile[st->draw_tile];
    /* neighbouring vertices often share a color: one-entry memo per program */
    uint32_t in_word = (uint32_t)src->r | (uint32_t)src->g << 8 | (uint32_t)src->b << 16 | (uint32_t)src->a << 24;
    if (!st->cc_memo_valid || st->cc_memo_in != in_word || st->cc_memo_stamp != st->prog_stamp) {
        st->cc_memo_out = cc_run_word(&st->prog, in_word);
        st->cc_memo_in = in_word;
        st->cc_memo_stamp = st->prog_stamp;
        st->cc_memo_valid = 1;
    }
    uint32_t c = st->cc_memo_out;
    out->x = src->x, out->y = src->y, out->z = src->z;
    out->r = (uint8_t)c, out->g = (uint8_t)(c >> 8), out->b = (uint8_t)(c >> 16), out->a = (uint8_t)(c >> 24);
    out->s = tex_coord(src->s, st->tex_sc, tile->shifts, tile->uls);
    out->t = tex_coord(src->t, st->tex_tc, tile->shiftt, tile->ult);
}

/* a vertex is shaded once per state: triangles sharing it reuse the result */
static const GeVtx *shaded(RspState *st, uint32_t i) {
    RspVtx *r = &st->vtx[i];
    if (r->stamp != st->shade_stamp) {
        PROF_BEGIN_F();
        st->cnt.shades++;
        shade_vtx(st, &r->v, two_cycle(st), &r->shaded);
        r->stamp = st->shade_stamp;
        PROF_END_F(st, PROF_SHADE);
    }
    return &r->shaded;
}

#ifdef RSP_SEG6_COUNT
unsigned rsp_seg6_vtx, rsp_seg6_tris_frame;
int rsp_seg6_now;
unsigned rsp_seg6_drop[4]; /* room, missing tex, alpha 0, drawn */
#define SEG6_DROP(i) do { if (rsp_seg6_now) rsp_seg6_drop[i]++; } while (0)
#else
#define SEG6_DROP(i) do { } while (0)
#endif
static void draw_tri(RspState *st, uint32_t a, uint32_t b, uint32_t c) {
    a >>= 1, b >>= 1, c >>= 1; /* F3DEX2 indices are stored doubled */
    if (a >= RSP_VTX_MAX || b >= RSP_VTX_MAX || c >= RSP_VTX_MAX) {
        st->cnt.tris_oob++;
        return;
    }
    if ((st->geometry_mode & G_CULL_BOTH) == G_CULL_BOTH) return;
    if (st->portal_addr && rsp_portal_hit(st)) { /* textured from the off-screen target: its triangles instead */
        if (!st->portal_drawn) flush_model(st), flush_depth(st), rsp_portal_draw(st, a, b, c);
        return;
    }
    /* a pre-rendered room: the N64 paints the background over the room's opaque geometry (kept for its
     * depth only); the DS orders by depth alone, so that geometry is left out */
    if (st->in_room && st->bg_prev && !(st->other_l & FORCE_BL)) { SEG6_DROP(0); return; }
    if (!st->tcache) {
        flush_model(st);
        flush_poly(st, 31, 0);
        st->cnt.tris++;
        st->be->triangle(st->be->ctx, &st->vtx[a].v, &st->vtx[b].v, &st->vtx[c].v);
        return;
    }
    flush_tex(st); /* before shading: it picks the tile the texture coordinates follow */
#ifndef RSP_DRAW_MISSING
    if (st->tex_missing) { SEG6_DROP(1); return; }
#endif
    const GeVtx *va = shaded(st, a);
    /* N64: only a blending render mode (FORCE_BL) makes the combiner alpha a transparency; otherwise the
     * surface is opaque, and with G_FOG the shade alpha is the fog factor anyway */
    int alpha31 = blend_uses_alpha(st) ? va->a >> 3 : 31;
    if (!alpha31) { SEG6_DROP(2); return; } /* DS alpha 0 draws wireframe; the N64 polygon is invisible */
    SEG6_DROP(3);
    const GeVtx *vb = shaded(st, b), *vc = shaded(st, c);
    flush_model(st);
    flush_depth(st);
    flush_poly(st, alpha31, flush_fog(st));
#ifdef RSP_PICK_X /* debug probe: the triangles over pixel (RSP_PICK_X, RSP_PICK_Y), in draw order, every RSP_PICK_EVERY frames */
#ifndef RSP_PICK_EVERY
#define RSP_PICK_EVERY 64
#endif
#ifndef RSP_PICK_MAX
#define RSP_PICK_MAX 5
#endif
    {
        extern int ge_nds_pick(const GeVtx *a, const GeVtx *b, const GeVtx *c, int px, int py, int32_t *w);
        extern void dsi_print(const char *s);
        extern void dsi_screen_clear(void);
        extern int dsi_quiet;
        static int sHits;
        static uint32_t sFrame;
        int32_t w;
        if (sFrame != st->tcache->frame) sFrame = st->tcache->frame, sHits = 0;
        if (!(sFrame % RSP_PICK_EVERY) && ge_nds_pick(va, vb, vc, RSP_PICK_X, RSP_PICK_Y, &w)) {
            if (!sHits++) {
                char h[40];
                dsi_screen_clear(), dsi_quiet = 1;
                snprintf(h, sizeof h, "PICK %d,%d frame %lu", RSP_PICK_X, RSP_PICK_Y, (unsigned long)sFrame);
                dsi_print(h);
                snprintf(h, sizeof h, "fog %02x%02x%02x%02x m%d o%d", st->fog_color[0], st->fog_color[1],
                         st->fog_color[2], st->fog_color[3], st->fog_fm, st->fog_fo);
                dsi_print(h);
            }
            if (sHits <= RSP_PICK_MAX) {
                char b[64];
                TexDesc d;
                uint32_t sig = 0;
                int ok = !rdp_tex_desc(&st->rdp, st->draw_tile, &d);
                if (ok) sig = (uint32_t)tex_byte(d.addr) << 24 | (uint32_t)tex_byte(d.addr + 1) << 16 |
                              (uint32_t)tex_byte(d.addr + 2) << 8 | tex_byte(d.addr + 3);
                snprintf(b, sizeof b, "%d c%06lx%08lx L%08lx", sHits, (unsigned long)(st->combine >> 32) & 0xFFFFFF,
                         (unsigned long)(uint32_t)st->combine, (unsigned long)st->other_l);
                dsi_print(b);
                snprintf(b, sizeof b, " g%06lx d%d a%d tp%d bk%d w%ld", (unsigned long)st->geometry_mode & 0xFFFFFF,
                         st->depth_mode_sent, alpha31, st->tp_on, st->tex_baked, (long)(w >> 12));
                dsi_print(b);
                {
                    extern void fog_debug(int16_t fm, int16_t fo, const uint8_t color[4], const int32_t proj[16],
                                          int32_t d, int *n64, int *ds);
                    int fn, fd;
                    fog_debug(st->fog_fm, st->fog_fo, st->fog_color, st->proj, w >> 9, &fn, &fd);
                    snprintf(b, sizeof b, " fog%d dep%ld n64 %d ds %d", fog_poly_wants(st->geometry_mode, st->other_l),
                             (long)(w >> 9), fn, fd);
                    dsi_print(b);
                }
                snprintf(b, sizeof b, " t%d f%d%d %dx%d %08lx s%d,%d", st->draw_tile, ok ? d.fmt : 9, ok ? d.siz : 9,
                         ok ? d.width : 0, ok ? d.height : 0, (unsigned long)sig, st->rdp.tile[st->draw_tile].shifts,
                         st->rdp.tile[st->draw_tile].shiftt);
                dsi_print(b);
                snprintf(b, sizeof b, " v%02x%02x%02x %02x%02x%02x %02x%02x%02x p%02x%02x%02x%02x", va->r, va->g,
                         va->b, vb->r, vb->g, vb->b, vc->r, vc->g, vc->b, st->prim[0], st->prim[1], st->prim[2],
                         st->prim[3]);
                dsi_print(b);
#ifdef RSP_PICK_LIGHTS
                {
                    const RspLights *L = &st->lights;
                    const RspVtx *r = &st->vtx[a];
                    snprintf(b, sizeof b, " n%d,%d,%d sh%02x%02x%02x L%d am%02x%02x%02x", r->nx, r->ny, r->nz, r->v.r,
                             r->v.g, r->v.b, L->count, L->slot[L->count].col[0], L->slot[L->count].col[1],
                             L->slot[L->count].col[2]);
                    dsi_print(b);
                    for (int i = 0; i < L->count && i < 2; i++) {
                        snprintf(b, sizeof b, "  l%d %02x%02x%02x d%d,%d,%d k%ld,%ld,%ld", i, L->slot[i].col[0],
                                 L->slot[i].col[1], L->slot[i].col[2], L->slot[i].dir[0], L->slot[i].dir[1],
                                 L->slot[i].dir[2], (long)st->light_coeff[i][0], (long)st->light_coeff[i][1],
                                 (long)st->light_coeff[i][2]);
                        dsi_print(b);
                    }
                }
#endif
            }
        }
    }
#endif
    st->cnt.tris++;
#ifdef RSP_TRI_LOG /* debug: state of triangles matching RSP_TRI_LOG_IF (an expression over st) */
    {
        static int sLeft = RSP_TRI_LOG;
        static uint64_t sSeen[RSP_TRI_LOG];
        int dup = 0;
        for (int i = 0; i < RSP_TRI_LOG - sLeft; i++) dup |= sSeen[i] == (st->combine ^ (uint64_t)st->other_l << 40);
        if (sLeft > 0 && !dup && dsi_print && (RSP_TRI_LOG_IF)) {
            char b[64];
            const RdpTile *tl = &st->rdp.tile[st->draw_tile];
            sSeen[RSP_TRI_LOG - sLeft] = st->combine ^ (uint64_t)st->other_l << 40;
            sLeft--;
            snprintf(b, sizeof b, "%06lx%08lx L%08lx f%d%d %dx%d a%d t%d g%lx\n", (unsigned long)(st->combine >> 32),
                     (unsigned long)(uint32_t)st->combine, (unsigned long)st->other_l, tl->fmt, tl->siz,
                     (tl->lrs - tl->uls) / 4 + 1, (tl->lrt - tl->ult) / 4 + 1, alpha31,
                     st->tex_bound ? st->tex_bound->format : -1, (unsigned long)st->geometry_mode);
            dsi_print(b);
            snprintf(b, sizeof b, "st %d,%d %d,%d %d,%d sc%x,%x sh%d,%d\n", va->s, va->t, vb->s, vb->t, vc->s, vc->t,
                     st->tex_sc, st->tex_tc, tl->shifts, tl->shiftt);
            dsi_print(b);
        }
    }
#endif
    PROF_BEGIN_F();
    if (st->tp_on == 1) {
        rsp_tp_stats[0]++;
        if (st->tex_bound != st->tp_tex0) st->be->bind_texture(st->be->ctx, st->tp_tex0), st->tex_bound = st->tp_tex0;
        st->be->triangle(st->be->ctx, va, vb, vc);
        /* pass 2: TEXEL1's texture and coordinates, alpha k, over the same depth */
        const RdpTile *t1 = &st->rdp.tile[(st->tex_tile + 1) & 7];
        GeVtx p[3];
        const GeVtx *pv[3] = {va, vb, vc};
        const uint32_t ix[3] = {a, b, c};
        for (int i = 0; i < 3; i++) {
            /* field by field: a 14-byte struct copy is a call to memcpy in main RAM */
            p[i].x = pv[i]->x, p[i].y = pv[i]->y, p[i].z = pv[i]->z;
            p[i].r = pv[i]->r, p[i].g = pv[i]->g, p[i].b = pv[i]->b, p[i].a = pv[i]->a;
            p[i].s = tex_coord(st->vtx[ix[i]].v.s, st->tex_sc, t1->shifts, t1->uls);
            p[i].t = tex_coord(st->vtx[ix[i]].v.t, st->tex_tc, t1->shiftt, t1->ult);
        }
        st->be->bind_texture(st->be->ctx, st->tp_tex1);
        st->tex_bound = st->tp_tex1;
        if (st->be->set_poly_equal) st->be->set_poly_equal(st->be->ctx, 1);
        st->be->set_poly(st->be->ctx, cull_mode(st->geometry_mode), st->tp_alpha);
        st->be->triangle(st->be->ctx, &p[0], &p[1], &p[2]);
        if (st->be->set_poly_equal) st->be->set_poly_equal(st->be->ctx, 0);
        st->poly_sent = -1; /* pass 1 of the next triangle sets its own */
    } else {
        st->be->triangle(st->be->ctx, va, vb, vc);
    }
    PROF_END_F(st, PROF_GE);
}

static uint32_t cycle_type(const RspState *st) {
    return st->other_h & (3u << G_MDSFT_CYCLETYPE);
}

/* 10.2 N64 screen (320x240) -> DS pixels */
static int16_t rect_x(uint32_t v) { return (int16_t)(v * 256 / (320 * 4)); }
static int16_t rect_y(uint32_t v) { return (int16_t)(v * 192 / (240 * 4)); }

/* s10.5 rectangle coordinate -> t16 of the tile (offset, as tex_coord) */
static int16_t rect_coord(int32_t v, uint16_t ul) {
    v = (v - ((int32_t)ul << 3)) >> 1;
    return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

uint64_t rsp_dbg_combine; /* debug: state of the last rect */
uint32_t rsp_dbg_other_h;
uint8_t rsp_dbg_prim[4];

/* tile < 0: FILLRECT. halves: RDPHALF_1 and RDPHALF_2 words of a TEXRECT. */
/* debug (DSI_RECT_DUMP): report dropped rectangles */
extern int ge_nds_dump_rects __attribute__((weak));
extern void dsi_print(const char *s) __attribute__((weak));
static void rect_dropped(const RspState *st, const char *why, uint32_t a) {
    if (&ge_nds_dump_rects && ge_nds_dump_rects > 0 && dsi_print) {
        char b[64];
        ge_nds_dump_rects--;
        snprintf(b, sizeof b, "D %s %lx %06lx", why, (unsigned long)a, (unsigned long)(st->combine >> 32) & 0xFFFFFF);
        dsi_print(b);
    }
}

/* A rect textured from the captured frame (the pause background): N64 texel (s, t) of the 320x240 image is
 * DS texel (s, t) * 4 / 5 of the 256x192 capture. */
static void draw_cap_rect(RspState *st, GeRect *r, int flip, uint32_t h1, uint32_t h2, uint32_t w, uint32_t h,
                          uint32_t cyc) {
    st->cap_rects++;
    if (!st->cap_tex) return;
    int32_t s0 = (int16_t)(h1 >> 16), t0 = (int16_t)h1;
    int32_t dsdx = (int16_t)(h2 >> 16), dtdy = (int16_t)h2;
    if (cyc == G_CYC_COPY) dsdx >>= 2;
    int32_t ds_x = (dsdx * (int32_t)(flip ? h : w)) >> 7, dt_y = (dtdy * (int32_t)(flip ? w : h)) >> 7;
    int32_t s[4] = {s0, s0, s0, s0}, t[4] = {t0, t0, t0, t0};
    if (!flip) s[1] += ds_x, s[3] += ds_x, t[2] += dt_y, t[3] += dt_y;
    else s[2] += ds_x, s[3] += ds_x, t[1] += dt_y, t[3] += dt_y;
    for (int i = 0; i < 4; i++) r->s[i] = (int16_t)(s[i] * 2 / 5), r->t[i] = (int16_t)(t[i] * 2 / 5); /* s10.5 -> 12.4 */
    if (!st->tex_bound_valid || st->tex_bound != st->cap_tex) st->be->bind_texture(st->be->ctx, st->cap_tex);
    st->tex_bound = st->cap_tex, st->tex_bound_valid = 1;
    st->tex_dirty = 1;
    r->z = next_layer(st);
    st->be->rect(st->be->ctx, r);
}

static void draw_rect(RspState *st, uint32_t w0, uint32_t w1, int tile, int flip, uint32_t h1, uint32_t h2) {
    if (!st->tcache || !st->be->rect || st->portal_rec) return;
    uint32_t lrx = (w0 >> 12) & 0xFFF, lry = w0 & 0xFFF, ulx = (w1 >> 12) & 0xFFF, uly = w1 & 0xFFF;
    uint32_t cyc = cycle_type(st);
    if (cyc == G_CYC_COPY || cyc == G_CYC_FILL) lrx += 4, lry += 4; /* inclusive lower-right */
    /* full-screen fills in 1/2-cycle mode end at 319 / 239 exclusive (z_kankyo.c, fades): the N64 VI crops that
     * last column/row, the 320 -> 256 mapping would leave a whole DS column uncovered */
    if (lrx >= 319 * 4 && lrx < 320 * 4) lrx = 320 * 4;
    if (lry >= 239 * 4 && lry < 240 * 4) lry = 240 * 4;
    if (lrx <= ulx || lry <= uly) {
        rect_dropped(st, "size", w1);
        return;
    }
    if (st->cimg && st->cimg == st->zimg) {
        rect_dropped(st, "zimg", w1);
        return; /* z-buffer clear: the GE clears depth itself */
    }
    /* a fill over the whole screen is the frame clear: drawn as a quad it would hide the 3D behind it */
    if (cyc == G_CYC_FILL && ulx == 0 && uly == 0 && lrx >= 320 * 4 && lry >= 240 * 4) {
        if (st->be->set_clear) st->be->set_clear(st->be->ctx, st->fill[0], st->fill[1], st->fill[2]);
        return;
    }

    GeRect r;
    memset(&r, 0, sizeof(r));
    rsp_dbg_combine = st->combine, rsp_dbg_other_h = st->other_h;
    memcpy(rsp_dbg_prim, st->prim, 4);
    r.x0 = rect_x(ulx), r.y0 = rect_y(uly), r.x1 = rect_x(lrx), r.y1 = rect_y(lry);
    uint8_t c[4] = {255, 255, 255, 255};
    int textured = 0;
    if (cyc == G_CYC_FILL) {
        for (int i = 0; i < 4; i++) c[i] = st->fill[i];
    } else if (cyc == G_CYC_COPY) {
        textured = tile >= 0; /* copy = TEXEL0 only */
    } else {
        CcInputs in;
        for (int i = 0; i < 4; i++) in.shade[i] = st->fill[i], in.prim[i] = st->prim[i], in.env[i] = st->env[i];
        in.prim_lod = st->prim_lod;
        int two = cyc == G_CYC_2CYCLE;
        cc_eval(st->combine, two, &in, c);
        textured = tile >= 0 && cc_uses_texture(st->combine, two);
        if (!(c[3] >> 3)) {
            rect_dropped(st, "alpha", (uint32_t)c[3] | (uint32_t)st->prim[3] << 8 | (uint32_t)st->prim_lod << 16);
            return;
        }
    }
    r.r = c[0], r.g = c[1], r.b = c[2], r.a = c[3];

    if (textured && st->cap_addr) {
        const uint8_t *a = st->rdp.loaded[st->rdp.tile[tile & 7].tmem != 0].addr;
        if (a >= st->cap_addr && a < st->cap_addr + st->cap_bytes) {
            draw_cap_rect(st, &r, flip, h1, h2, lrx - ulx, lry - uly, cyc);
            return;
        }
    }

    const GeTex *baked = 0;
    if (textured && cyc != G_CYC_COPY) {
        /* both texels read: combined on the CPU into one texture that already holds color and alpha */
        PROF_BEGIN();
        int pw = (int)(lrx >> 2) - (int)(ulx >> 2), ph = (int)(lry >> 2) - (int)(uly >> 2);
        int tw = 0, th = 0;
        baked = rect_bake(st, tile, flip, (int16_t)(h1 >> 16), (int16_t)h1, (int16_t)(h2 >> 16), (int16_t)h2, pw, ph,
                          &tw, &th);
        PROF_END(st, PROF_TEX);
        if (baked) {
            r.r = r.g = r.b = r.a = 255;
            for (int i = 0; i < 4; i++) r.s[i] = (int16_t)((i & 1) ? tw * 16 : 0), r.t[i] = (int16_t)((i & 2) ? th * 16 : 0);
            if (!st->tex_bound_valid || st->tex_bound != baked) st->be->bind_texture(st->be->ctx, baked);
            st->tex_bound = baked, st->tex_bound_valid = 1;
            textured = 0;
        }
    }

    if (textured) {
        const RdpTile *td = &st->rdp.tile[tile & 7];
        int32_t s0 = (int16_t)(h1 >> 16), t0 = (int16_t)h1;
        int32_t dsdx = (int16_t)(h2 >> 16), dtdy = (int16_t)h2;
        if (cyc == G_CYC_COPY) dsdx >>= 2;
        int32_t w = (int32_t)(lrx - ulx), h = (int32_t)(lry - uly);
        int32_t ds_x = (dsdx * (flip ? h : w)) >> 7, dt_y = (dtdy * (flip ? w : h)) >> 7;
        /* corners ul, ur, ll, lr: without flip s follows x and t follows y */
        int32_t s[4] = {s0, s0, s0, s0}, t[4] = {t0, t0, t0, t0};
        if (!flip) s[1] += ds_x, s[3] += ds_x, t[2] += dt_y, t[3] += dt_y;
        else s[2] += ds_x, s[3] += ds_x, t[1] += dt_y, t[3] += dt_y;
        for (int i = 0; i < 4; i++) r.s[i] = rect_coord(s[i], td->uls), r.t[i] = rect_coord(t[i], td->ult);
    }
    if (!baked) bind_tile(st, tile, textured);
    st->tex_dirty = 1; /* triangles bind their own tile again */
    r.z = next_layer(st);
    st->be->rect(st->be->ctx, &r);
}

static void tri_word(RspState *st, uint32_t w) {
    draw_tri(st, (w >> 16) & 0xFF, (w >> 8) & 0xFF, w & 0xFF);
}

static void moveword(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t index = (w0 >> 16) & 0xFF;
    uint32_t offset = w0 & 0xFFFF;
    switch (index) {
        case G_MW_SEGMENT:
            st->seg[(offset / 4) & 0xF] = w1;
            break;
        case G_MW_FOG:
            st->fog_fm = (int16_t)(w1 >> 16), st->fog_fo = (int16_t)w1;
            break;
        case G_MW_NUMLIGHT: {
            uint32_t n = w1 / 24;
            st->lights.count = (int)(n > RSP_LIGHTS_MAX ? RSP_LIGHTS_MAX : n);
            st->lights_dirty = 1;
            break;
        }
        default:
            break;
    }
}

static void matrix(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t p = (w0 & 0xFF) ^ G_MTX_PUSH; /* F3DEX2 stores the push bit inverted */
    const uint32_t *words = resolve(st, w1);
    if (!words) return;
    int32_t m[16];
    mtx_n64_read(words, m);
    int32_t *dst;
    if (p & G_MTX_PROJECTION) {
        dst = st->proj;
    } else {
        if (p & G_MTX_PUSH) {
            if (st->model_top + 1 < RSP_MTX_DEPTH) {
                memcpy(st->model[st->model_top + 1], st->model[st->model_top], sizeof(m));
                st->model_top++;
            }
        }
        dst = st->model[st->model_top];
        st->model_dirty = 1;
        st->lights_dirty = 1;
    }
    if (p & G_MTX_LOAD) {
        memcpy(dst, m, sizeof(m));
    } else {
        mtx_mul(m, dst, dst); /* N64: new = M * current */
    }
    if (p & G_MTX_PROJECTION) {
        int32_t g[16];
        mtx_ge_proj(st->proj, g);
        st->be->load_projection(st->be->ctx, g);
    }
}

static void pop_matrix(RspState *st, uint32_t w1) {
    uint32_t n = w1 / 64;
    while (n--) {
        if (st->model_top == 0) {
            st->cnt.mtx_pop_empty++;
            return;
        }
        st->model_top--;
        st->model_dirty = 1;
        st->lights_dirty = 1;
    }
}

/* N64 viewport (quarter pixels, 320x240) -> DS pixels (256x192). */
static void viewport(RspState *st, const Vp_t *vp) {
    int x0 = (vp->vtrans[0] - vp->vscale[0]) / 4;
    int y0 = (vp->vtrans[1] - vp->vscale[1]) / 4;
    int w = 2 * vp->vscale[0] / 4;
    int h = 2 * vp->vscale[1] / 4;
    if (h < 0) h = -h;
    if (st->portal_rec) st->portal_w = (uint16_t)w, st->portal_h = (uint16_t)h;
    st->be->set_viewport(st->be->ctx, x0 * 256 / 320, y0 * 192 / 240, w * 256 / 320, h * 192 / 240);
}

static void movemem(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t index = w0 & 0xFF;
    const void *src = resolve(st, w1);
    if (!src) return;
    switch (index) {
        case G_MV_VIEWPORT:
            viewport(st, src);
            break;
        case G_MV_LIGHT: {
            int slot = (int)(((w0 >> 8) & 0xFF) * 8) / 24 - 2;
            if (slot >= 0 && slot <= RSP_LIGHTS_MAX) {
                const Light_t *l = src;
                for (int k = 0; k < 3; k++) {
                    st->lights.slot[slot].col[k] = l->col[k];
                    st->lights.slot[slot].dir[k] = l->dir[k];
                }
                st->lights_dirty = 1;
            }
            break;
        }
        default:
            break;
    }
}

static void color8(uint32_t w1, uint8_t c[4]) {
    c[0] = (uint8_t)(w1 >> 24), c[1] = (uint8_t)(w1 >> 16), c[2] = (uint8_t)(w1 >> 8), c[3] = (uint8_t)w1;
}

/* RDP and texture-related commands. Returns 0 if op is not one of them. */
static int rdp_cmd(RspState *st, uint8_t op, uint32_t w0, uint32_t w1) {
    if (op != G_SETTIMG && op != G_SETCIMG && op != G_SETZIMG && op != G_SETFILLCOLOR && op != G_SETFOGCOLOR) {
        if (++st->shade_stamp == 0) st->shade_stamp = 1; /* 0 marks freshly loaded vertices */
    }
    switch (op) {
        case G_TEXTURE:
            st->tex_sc = (uint16_t)(w1 >> 16);
            st->tex_tc = (uint16_t)w1;
            st->tex_tile = (uint8_t)((w0 >> 8) & 7);
            st->tex_on = (w0 & 0xFF) != 0;
            break;
        case G_SETOTHERMODE_H: {
            uint32_t len = (w0 & 0xFF) + 1, shift = 32 - ((w0 >> 8) & 0xFF) - len;
            uint32_t mask = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << shift;
            st->other_h = (st->other_h & ~mask) | (w1 & mask);
            break;
        }
        case G_SETOTHERMODE_L: {
            uint32_t len = (w0 & 0xFF) + 1, shift = 32 - ((w0 >> 8) & 0xFF) - len;
            uint32_t mask = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << shift;
            st->other_l = (st->other_l & ~mask) | (w1 & mask);
            break;
        }
        case G_RDPSETOTHERMODE: /* gDPSetOtherMode: both words at once */
            st->other_h = w0 & 0x00FFFFFFu;
            st->other_l = w1;
            break;
        case G_SETTIMG:
            rdp_set_timg(&st->rdp, w0, resolve(st, w1));
            return 1; /* no texture change until a load */
        case G_SETTILE:
            rdp_set_tile(&st->rdp, w0, w1);
            break;
        case G_SETTILESIZE:
            rdp_set_tile_size(&st->rdp, w0, w1);
            break;
        case G_LOADBLOCK:
            rdp_load_block(&st->rdp, w0, w1);
            break;
        case G_LOADTILE:
            rdp_load_tile(&st->rdp, w0, w1);
            break;
        case G_LOADTLUT:
            rdp_load_tlut(&st->rdp, w0, w1);
            break;
        case G_SETPRIMCOLOR:
            color8(w1, st->prim);
            if (st->prim_lod != (uint8_t)w0) st->tex_dirty = 1, st->shade_stamp++; /* texel mask: cc_texel_mask */
            st->prim_lod = (uint8_t)w0;
            if (st->tex_baked || st->tp_on) st->tex_dirty = 1; /* baked texture / pass-2 alpha depend on prim */
            return 1;
        case G_SETENVCOLOR:
            color8(w1, st->env);
            if (st->tex_baked || st->tp_on) st->tex_dirty = 1;
            return 1;
        case G_SETFOGCOLOR:
            color8(w1, st->fog_color);
            return 1;
        case G_SETFILLCOLOR: {
            uint32_t c = w1 & 0xFFFF;
            st->fill[0] = (uint8_t)(((c >> 11) << 3) | ((c >> 11) >> 2));
            st->fill[1] = (uint8_t)((((c >> 6) & 31) << 3) | (((c >> 6) & 31) >> 2));
            st->fill[2] = (uint8_t)((((c >> 1) & 31) << 3) | (((c >> 1) & 31) >> 2));
            st->fill[3] = (c & 1) ? 255 : 0;
            return 1;
        }
        case G_SETCIMG:
            st->cimg = w1;
            rsp_portal_cimg(st, w0, w1);
            return 1;
        case G_SETZIMG:
            st->zimg = w1;
            return 1;
        case G_SETCOMBINE:
            st->combine = ((uint64_t)(w0 & 0xFFFFFF) << 32) | w1;
            break;
        default:
            return 0;
    }
    st->tex_dirty = 1;
    return 1;
}

/* Opcodes that are valid but need no work at this stage. */
static int ignored(uint8_t op) {
    switch (op) {
        case G_NOOP:
        case G_SPNOOP:
        case G_BRANCH_Z:
        case G_RDPHALF_1:
        case G_RDPHALF_2:
            return 1;
        default:
            return op >= 0xE4; /* RDP commands (M1b) */
    }
}

extern void ge_cpu_clip(const GeVtx *v, int32_t c[4]) __attribute__((weak));

/* G_CULLDL: 1 when vertices v0..vn (doubled indices) all lie outside one clip plane (left, right, below,
 * above, behind), with the matrices the triangles would use; z far is not tested */
static int cull_dl(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t a = (w0 & 0xFFFF) >> 1, b = (w1 & 0xFFFF) >> 1;
    if (!ge_cpu_clip || a > b || b >= RSP_VTX_MAX) return 0;
    flush_model(st);
    int all = 31;
    for (uint32_t i = a; i <= b && all; i++) {
        int32_t c[4];
        ge_cpu_clip(&st->vtx[i].v, c);
        all &= (c[0] < -c[3]) | (c[0] > c[3]) << 1 | (c[1] < -c[3]) << 2 | (c[1] > c[3]) << 3 | (c[3] <= 0) << 4;
    }
    return all != 0;
}

int rsp_run(RspState *st, const Gfx *dl) {
    st->zseen_prev = st->zseen; /* one run per frame */
    st->bg_prev = st->bg_now, st->bg_now = 0, st->in_room = 0, st->in_sky = 0, st->room_seen = 0;
    st->zseen = 0, st->sky_layer = 0, st->ovl_layer = 0;
    st->fog_sent = 0;
    st->portal_addr = 0, st->portal_rec = 0;
    PROF_BEGIN();
    int r = rsp_run_inner(st, dl);
    PROF_END(st, PROF_DL);
    return r;
}

static int rsp_run_inner(RspState *st, const Gfx *dl) {
    const Gfx *stack[RSP_DL_DEPTH];
    int depth = 0;
    const Gfx *pc = dl;

    for (uint32_t budget = RSP_MAX_COMMANDS;; budget--) {
        if (budget == 0) return RSP_ERR_LOOP;
        uint32_t w0 = pc->words.w0, w1 = pc->words.w1;
        uint8_t op = OPCODE(w0);
        pc++;
        switch (op) {
            case G_VTX: {
#ifdef RSP_SEG6_COUNT /* debug: vertex loads from segment 6 (actor objects) this frame */
                { extern unsigned rsp_seg6_vtx, rsp_seg6_tris_frame; extern int rsp_seg6_now;
                  rsp_seg6_now = (w1 >> 24) == 0x06 || (w1 >> 24) == 0xF6; if (rsp_seg6_now) rsp_seg6_vtx++; }
#endif
                PROF_BEGIN();
                load_vertices(st, w0, w1);
                PROF_END(st, PROF_VTX);
                break;
            }
            case G_TRI1: {
                PROF_BEGIN_F();
                tri_word(st, w0);
                PROF_END_F(st, PROF_TRI);
                break;
            }
            case G_TRI2:
            case G_QUAD: {
                PROF_BEGIN_F();
                tri_word(st, w0);
                tri_word(st, w1);
                PROF_END_F(st, PROF_TRI);
                break;
            }
            case G_MOVEWORD:
                moveword(st, w0, w1);
                break;
            case G_MTX: {
                PROF_BEGIN();
                matrix(st, w0, w1);
                PROF_END(st, PROF_MTX);
                break;
            }
            case G_POPMTX:
                pop_matrix(st, w1);
                break;
            case G_GEOMETRYMODE:
                st->geometry_mode = (st->geometry_mode & (w0 | 0xFF000000u)) | w1;
                break;
            case G_MOVEMEM:
                movemem(st, w0, w1);
                break;
            case G_DL: {
                const Gfx *target = resolve(st, w1);
                if (!target) break;
                if (((w0 >> 16) & 0xFF) == G_DL_PUSH) {
                    if (depth == RSP_DL_DEPTH) return RSP_ERR_DEPTH;
                    stack[depth++] = pc;
                }
                pc = target;
                break;
            }
            case G_FILLRECT:
                draw_rect(st, w0, w1, -1, 0, 0, 0);
                break;
            case G_TEXRECT:
            case G_TEXRECTFLIP: {
                uint32_t h1 = pc[0].words.w1, h2 = pc[1].words.w1;
                pc += 2; /* RDPHALF_1, RDPHALF_2 */
                draw_rect(st, w0, w1, (int)((w1 >> 24) & 7), op == G_TEXRECTFLIP, h1, h2);
                break;
            }
            case 0x09: /* S2DEX G_BG_1CYC, G_BG_COPY: these numbers are unused in F3DEX2 */
            case 0x0A: {
                /* behind the world (W <= 800), in front of the sky layers */
                if (bg_rect_draw(st, resolve(st, w1), DEPTH_FAR_TOP - DEPTH_FAR_LAYERS * DEPTH_FAR_STEP)) st->bg_now = 1;
                break;
            }
            case 0x0B:         /* S2DEX G_OBJ_RENDERMODE */
            case G_LOAD_UCODE: /* the S2DEX switch around backgrounds */
                break;
            case G_NOOP:
                if ((w1 & 0xFFFFFFFEu) == 0x3D5E5200u) st->in_room = !(w1 & 1), st->room_seen |= st->in_room;
                if ((w1 & 0xFFFFFF00u) == 0x3D5E3D00u) {
                    st->in_sky = (w1 & 0xFF) == 1 || (w1 & 0xFF) == 2;
                    /* a pre-rendered room's skybox paints over the room geometry, like a background image */
                    if ((w1 & 0xFF) == 2 && st->room_seen) st->bg_now = 1;
                }
                break;
            case G_CULLDL:
                if (!cull_dl(st, w0, w1)) break;
                /* fall through: off screen, end this display list */
            case G_ENDDL:
                if (depth == 0) return RSP_OK;
                pc = stack[--depth];
                break;
            default:
                if (!rdp_cmd(st, op, w0, w1) && !ignored(op)) unknown(st, op);
                break;
        }
    }
}
