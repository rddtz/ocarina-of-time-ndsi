/*
 * F3DEX2 display-list decoder. Keeps the RSP state the game relies on and
 * hands final triangles to a GeBackend. No libnds and no float here.
 */
#include <stddef.h>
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
#include "rsp_priv.h"
#include "rsp_texgen.h"
#include "rsp_rebase.h"
#include "geo_cache.h"

#define OPCODE(w0) ((uint8_t)((w0) >> 24))
/* rare commands and debug probes: main RAM (DSi .twl section), the ITCM keeps the per-vertex/per-triangle code */
extern void dsi_print(const char *s) __attribute__((weak));
#define RSP_COLD __attribute__((section(".twl.rsp_cold"), noinline))

uint32_t (*rsp_prof_clock)(void);
static int rsp_run_inner(RspState *st, const Gfx *dl);

/* DSi game build: segment addresses carry 0xF in the top nibble (tools/mkvrom.py); RAM pointers
 * (0x02xxxxxx, ITCM 0x01FF8000) are used as they are. Untagged 0x0Yxxxxxx is still a segment
 * address, as in hand-built display lists. Mirrors game/port/include/segmented_address.h.
 * Seven rooms of Jabu-Jabu name the N64 code's gIdentityMtx (n64_gIdentityMtx: its N64 address, tools/mksyms.py);
 * other N64 RAM addresses have nothing behind them here. */
extern char n64_gIdentityMtx[] __attribute__((weak)), gIdentityMtx[] __attribute__((weak));
void *rsp_resolve_dsi(uint32_t w1, const uintptr_t seg[16]) {
    int is_ram = w1 >= 0x01FF8000u && w1 < 0x03000000u;
    if (w1 >= 0xF0000000u || (w1 >= 0x01000000u && w1 < 0x10000000u && !is_ram)) {
        uintptr_t base = seg[(w1 >> 24) & 0xF];
        if (base == 0) return NULL;
        return (void *)(base + (w1 & 0x00FFFFFFu));
    }
    if (w1 >= 0x80000000u) {
        if (w1 < 0x81FF8000u) return w1 == (uintptr_t)n64_gIdentityMtx ? gIdentityMtx : NULL;
        return (void *)(uintptr_t)(w1 & 0x1FFFFFFFu);
    }
    return w1 ? (void *)(uintptr_t)w1 : NULL;
}

#ifdef RSP_GBI_AUDIT
/* debug (NDS_EXTRA=-DRSP_GBI_AUDIT, off by default): display-list commands and features the decoder ignores or only
 * partly supports, counted since boot; dsi_gfx.c prints the nonzero ones. rsp_aud_op: commands that reached
 * ignored() or unknown(), syncs and no-ops left out. */
unsigned rsp_aud[RSP_AUD_N], rsp_aud_op[256], rsp_aud_scissor[2];
unsigned rsp_aud_last[8]; /* last odd LookAt (4 words); last flat / no-shade state: combine hi, lo, geometry mode, other_l */
const char *const rsp_aud_name[RSP_AUD_N] = {
    "AUD scissor<full",  "AUD primdepth",    "AUD blendcolor a", "AUD zs_prim tri",   "AUD flat tri",
    "AUD mw other idx",  "AUD mv other idx", "AUD lookat odd",   "AUD dl depth max",  "AUD dl overflow",
    "AUD dl loop",       "AUD mtx push full", "AUD mtx pop empty", "AUD culldl bad",   "AUD culldl culled",
    "AUD brz taken",     "AUD brz not",      "AUD brz bad",      "AUD load ucode",    "AUD s2dex rm",
    "AUD bg rect",       "AUD texrectflip",  "AUD tex level>0",  "AUD unknown op",    "AUD tri oob",
    "AUD bad addr",      "AUD noshade tri",  "AUD frames",
};
RSP_COLD static void aud_op(uint8_t op, uint32_t w0, uint32_t w1) {
    if (op == G_RDPLOADSYNC || op == G_RDPPIPESYNC || op == G_RDPTILESYNC || op == G_RDPFULLSYNC || op == G_NOOP ||
        op == G_SPNOOP)
        return;
    rsp_aud_op[op]++;
    if (op == G_SETSCISSOR && ((w0 & 0xFFFFFF) != 0 || (w1 & 0xFFFFFF) != ((320u * 4) << 12 | 240u * 4))) {
        rsp_aud[RSP_AUD_SCISSOR]++;
        rsp_aud_scissor[0] = w0 & 0xFFFFFF, rsp_aud_scissor[1] = w1 & 0xFFFFFF;
    }
    if (op == G_SETPRIMDEPTH) rsp_aud[RSP_AUD_PRIMDEPTH]++;
    if (op == G_SETBLENDCOLOR) rsp_aud[RSP_AUD_BLENDCOLOR] = (w1 & 0xFF) | 0x100; /* last threshold alpha */
}
RSP_COLD static void aud_tri(const RspState *st) {
    if (st->other_l & G_ZS_PRIM) rsp_aud[RSP_AUD_ZSPRIM]++;
    /* the combiner reads SHADE (color a, b, c, d or alpha a, b, c, d of either cycle) */
    uint32_t h = (uint32_t)(st->combine >> 32), l = (uint32_t)st->combine;
    int shade = ((h >> 20) & 15) == 4 || ((h >> 15) & 31) == 4 || ((h >> 12) & 7) == 4 || ((h >> 9) & 7) == 4 ||
                ((h >> 5) & 15) == 4 || (h & 31) == 4 || ((l >> 28) & 15) == 4 || ((l >> 24) & 15) == 4 ||
                ((l >> 21) & 7) == 4 || ((l >> 18) & 7) == 4 || ((l >> 15) & 7) == 4 || ((l >> 12) & 7) == 4 ||
                ((l >> 9) & 7) == 4 || ((l >> 6) & 7) == 4 || ((l >> 3) & 7) == 4 || (l & 7) == 4;
    int flat = shade && (st->geometry_mode & G_SHADE) && !(st->geometry_mode & G_SHADING_SMOOTH);
    int noshade = shade && !(st->geometry_mode & G_SHADE);
    if (flat) rsp_aud[RSP_AUD_FLAT]++;
    if (noshade) rsp_aud[RSP_AUD_NOSHADE]++;
    if (flat || noshade) rsp_aud_last[4] = h, rsp_aud_last[5] = l, rsp_aud_last[6] = st->geometry_mode, rsp_aud_last[7] = st->other_l;
}
#define AUD(k) (rsp_aud[RSP_AUD_##k]++)
#else
#define AUD(k) ((void)0)
#endif

static void *resolve(RspState *st, uint32_t w1) {
    void *p = st->resolve(w1, st->seg);
    if (!p) st->cnt.bad_addr++, AUD(BAD_ADDR);
#ifdef GEO_CACHE
    if (st->geo_rec) geo_rec_addr(w1, p);
#endif
    return p;
}

static void unknown(RspState *st, uint8_t op) {
    st->cnt.unknown_ops++;
    AUD(UNKNOWN);
    st->cnt.unknown_seen[op >> 3] |= (uint8_t)(1u << (op & 7));
}

/* lit colors of recent normals (key normal + 1, 0 = empty), valid until the next light_prepare */
static uint32_t sLitKey[32], sLitRgb[32];

static void load_vertices(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t n = (w0 >> 12) & 0xFF;
    uint32_t end = (w0 >> 1) & 0x7F;
    if (n > end || end > RSP_VTX_MAX) {
        st->cnt.tris_oob++;
        AUD(TRI_OOB);
        return;
    }
    const Vtx *src = resolve(st, w1);
    if (src) rsp_load_vertices_at(st, w0, src);
}

void rsp_load_vertices_at(RspState *st, uint32_t w0, const Vtx *src) {
    uint32_t n = (w0 >> 12) & 0xFF, end = (w0 >> 1) & 0x7F;
#ifdef OBJ_CACHE
    if (st->vtx_lost[0] | st->vtx_lost[1]) {
        uint64_t m = (n >= 64 ? ~0ull : (1ull << n) - 1) << (end - n);
        st->vtx_lost[0] &= ~(uint32_t)m, st->vtx_lost[1] &= ~(uint32_t)(m >> 32);
    }
#endif
    /* the slots of the last load: a modelview change right after it makes them a seam (rsp_rebase.c) */
    st->pend_lo = (uint8_t)(end - n), st->pend_n = (uint8_t)n;
    int lighting = (st->geometry_mode & G_LIGHTING) != 0;
    if (lighting && st->lights_dirty) {
        light_prepare(&st->lights, st->model[st->model_top], st->light_coeff);
        st->lights_dirty = 0;
        memset(sLitKey, 0, sizeof sLitKey);
    }
    st->cnt.vtx_loaded += n;
    RspVtx *d = &st->vtx[end - n];
    uint32_t last_n = 0xFFFFFFFFu; /* lit: the normal of the vertex before, whose color is last_rgb */
    uint8_t last_rgb[3] = {0, 0, 0};
    if (!((uintptr_t)src & 3)) {
        /* word copies: Vtx_t is (x, y), (z, flag), (s, t), (r, g, b, a), GeVtx (x, y), (s, t), (r, g, b, a), z,
         * and the normal bytes follow GeVtx as a word (the a byte lands in RspVtx's padding) */
        typedef uint32_t __attribute__((may_alias)) WordA;
        _Static_assert(offsetof(RspVtx, nx) == 16 && offsetof(RspVtx, v) == 0, "RspVtx layout");
        uint32_t last_c = 0;
        for (uint32_t i = 0; i < n; i++, d++) {
            const WordA *s = (const WordA *)&src[i].v;
            uint32_t xy = s[0], zf = s[1], st_ = s[2], cn = s[3];
            WordA *o = (WordA *)d;
            d->stamp = 0;
            o[0] = xy, o[1] = st_, o[4] = cn;
            d->v.z = (int16_t)zf;
            if (lighting) {
                uint32_t nw = cn & 0xFFFFFFu;
                if (nw != last_n) {
                    uint32_t h = (nw * 0x9E3779B1u) >> 27;
                    if (sLitKey[h] == nw + 1) {
                        last_c = sLitRgb[h];
                    } else {
                        light_vertex(&st->lights, st->light_coeff, (int8_t)cn, (int8_t)(cn >> 8), (int8_t)(cn >> 16),
                                     last_rgb);
                        last_c = (uint32_t)last_rgb[0] | (uint32_t)last_rgb[1] << 8 | (uint32_t)last_rgb[2] << 16;
                        sLitKey[h] = nw + 1, sLitRgb[h] = last_c;
                    }
                    last_n = nw;
                }
                cn = last_c | (cn & 0xFF000000u);
            }
            o[2] = cn;
        }
        if (lighting && (st->geometry_mode & G_TEXTURE_GEN)) rsp_texgen(st, &st->vtx[end - n], n);
        return;
    }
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
    if (lighting && (st->geometry_mode & G_TEXTURE_GEN)) rsp_texgen(st, &st->vtx[end - n], n);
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
int32_t rsp_next_layer(RspState *st) {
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
        d = rsp_next_layer(st);
    } else {
        st->zseen = 1;
        if (st->tcache && (st->other_l & ZMODE_DEC) == ZMODE_DEC) {
            mode = GE_DEPTH_DECAL;
#ifdef OBJ_CACHE
            if (!st->geo_resume) st->geo_resume = 2; /* a block may start after the decal */
#endif
        }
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
#ifdef RSP_NO_FOG
    return 0;
#endif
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

void rsp_bind_tile(RspState *st, int tile, int want) {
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
        rsp_bind_tile(st, st->draw_tile, mask != 0);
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
#define PROG_CACHE 512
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
#ifdef RSP_PICK_X /* debug probe: the triangles over pixel (RSP_PICK_X, RSP_PICK_Y), in draw order, every RSP_PICK_EVERY frames */
RSP_COLD static void rsp_pick(RspState *st, const GeVtx *va, const GeVtx *vb, const GeVtx *vc, uint32_t a, int alpha31) {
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
        int wind;
        if (sFrame != st->tcache->frame) sFrame = st->tcache->frame, sHits = 0;
        if (!(sFrame % RSP_PICK_EVERY) && (wind = ge_nds_pick(va, vb, vc, RSP_PICK_X, RSP_PICK_Y, &w))) {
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
#ifdef RSP_PICK_SHORT
                snprintf(b, sizeof b, "%d %04lx %dx%d d%d w%ld %02x%02x%02x %c%lx a%d", sHits, (unsigned long)(uint32_t)st->combine & 0xFFFF,
                         ok ? d.width : 0, ok ? d.height : 0, st->depth_mode_sent, (long)(w >> 8), va->r, va->g, va->b, wind == 1 ? 'L' : 'R',
                         (unsigned long)(st->geometry_mode >> 9) & 3, alpha31);
                dsi_print(b);
#ifdef RSP_PICK_LIGHTS
                if (sHits == RSP_PICK_LIGHTS) {
                    const RspLights *L = &st->lights;
                    const RspVtx *r = &st->vtx[a];
                    snprintf(b, sizeof b, "n%d,%d,%d L%d am%02x%02x%02x", r->nx, r->ny, r->nz, L->count,
                             L->slot[L->count].col[0], L->slot[L->count].col[1], L->slot[L->count].col[2]);
                    dsi_print(b);
                    {
                        const int32_t *m = st->model[st->model_top];
                        for (int i = 0; i < 4; i++) {
                            snprintf(b, sizeof b, "m %ld %ld %ld", (long)(m[i * 4] >> 8), (long)(m[i * 4 + 1] >> 8),
                                     (long)(m[i * 4 + 2] >> 8));
                            dsi_print(b);
                        }
                    }
                    for (int i = 0; i < L->count; i++) {
                        snprintf(b, sizeof b, "l%02x%02x%02x %d,%d,%d k%ld,%ld,%ld", L->slot[i].col[0], L->slot[i].col[1],
                                 L->slot[i].col[2], L->slot[i].dir[0], L->slot[i].dir[1], L->slot[i].dir[2],
                                 (long)st->light_coeff[i][0], (long)st->light_coeff[i][1], (long)st->light_coeff[i][2]);
                        dsi_print(b);
                    }
                }
#endif
                return;
#endif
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
}
#endif
#ifdef RSP_PICK_DROPS
RSP_COLD static void rsp_pick_drops(RspState *st, uint32_t a, uint32_t b, uint32_t c) {
    const GeVtx *pa = shaded(st, a), *pb = shaded(st, b), *pc = shaded(st, c);
    int al = blend_uses_alpha(st) ? pa->a >> 3 : 31;
    if (st->tex_missing || !al) flush_model(st), rsp_pick(st, pa, pb, pc, a, st->tex_missing ? 99 : al);
}
#endif
#if !defined(RSP_PICK_X) && !defined(RSP_PICK_DROPS) && !defined(RSP_TRI_LOG) && !defined(RSP_SEG6_COUNT) && \
    !defined(RSP_SEG6_ONTOP)
#define TRI_FAST 1
#else
#define TRI_FAST 0
#endif
static void draw_tri(RspState *st, uint32_t a, uint32_t b, uint32_t c) {
    a >>= 1, b >>= 1, c >>= 1; /* F3DEX2 indices are stored doubled */
    if (a >= RSP_VTX_MAX || b >= RSP_VTX_MAX || c >= RSP_VTX_MAX) {
        st->cnt.tris_oob++;
        AUD(TRI_OOB);
        return;
    }
#ifdef OBJ_CACHE
    if ((st->vtx_lost[a >> 5] >> (a & 31) | st->vtx_lost[b >> 5] >> (b & 31) | st->vtx_lost[c >> 5] >> (c & 31)) & 1)
        obj_lost(st);
#endif
    /* no command but vertex loads and triangles since a z-buffered single-pass triangle (translucent: of the same
     * polygon alpha): the checks and flushes below would give the same answers and send nothing */
    if (TRI_FAST && st->tri_fast) {
        const GeVtx *va = shaded(st, a);
        if (st->tri_fast == 1 || (va->a >> 3) + 2 == st->tri_fast) { /* translucent: the same polygon alpha */
            const GeVtx *vb = shaded(st, b), *vc = shaded(st, c);
            st->cnt.tris++;
            st->be->triangle(st->be->ctx, va, vb, vc);
            return;
        }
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
#ifdef RSP_PICK_DROPS /* probe the triangles dropped below too: a99 texture missing, a0 alpha 0 */
    rsp_pick_drops(st, a, b, c);
#endif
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
#ifdef RSP_GBI_AUDIT
    aud_tri(st);
#endif
#ifdef RSP_PICK_X
    rsp_pick(st, va, vb, vc, a, alpha31);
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
        /* flush_depth sent the game depth (no layer taken), alpha 31 whatever the vertices */
        st->tri_fast = TRI_FAST && !st->portal_addr && (st->geometry_mode & G_ZBUFFER) && (st->other_l & Z_CMP)
                           ? (blend_uses_alpha(st) ? 2 + alpha31 : 1)
                           : 0;
    }
    PROF_END_F(st, PROF_GE);
}

static uint32_t cycle_type(const RspState *st) {
    return st->other_h & (3u << G_MDSFT_CYCLETYPE);
}

static void tri_word(RspState *st, uint32_t w) {
    draw_tri(st, (w >> 16) & 0xFF, (w >> 8) & 0xFF, w & 0xFF);
}

static void moveword(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t index = (w0 >> 16) & 0xFF;
    uint32_t offset = w0 & 0xFFFF;
    switch (index) {
        case G_MW_SEGMENT:
#ifdef GEO_CACHE
            if (st->geo_rec) geo_rec_abort(); /* also G_MW_NUMLIGHT below: the lights are not a block's */
#endif
            st->seg[(offset / 4) & 0xF] = w1;
            break;
        case G_MW_FOG:
            st->fog_fm = (int16_t)(w1 >> 16), st->fog_fo = (int16_t)w1;
            break;
        case G_MW_NUMLIGHT: {
#ifdef GEO_CACHE
            if (st->geo_rec) geo_rec_abort();
#endif
            uint32_t n = w1 / 24;
            st->lights.count = (int)(n > RSP_LIGHTS_MAX ? RSP_LIGHTS_MAX : n);
            st->lights_dirty = 1;
            break;
        }
        default:
#ifdef RSP_GBI_AUDIT
            rsp_aud[RSP_AUD_MW_OTHER] |= 1u << (index & 31); /* G_MW_* index bits */
#endif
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
            } else {
                AUD(MTX_PUSH_FULL);
            }
        }
        dst = st->model[st->model_top];
        st->model_dirty = 1;
        st->lights_dirty = 1;
    }
    int32_t old[16];
    int rebase = !(p & G_MTX_PROJECTION) && st->pend_n;
    if (rebase) memcpy(old, dst, sizeof old);
    if (p & G_MTX_LOAD) {
        memcpy(dst, m, sizeof(m));
    } else {
        mtx_mul(m, dst, dst); /* N64: new = M * current */
    }
    if (rebase) rsp_seam(st, old);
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
            AUD(MTX_POP_EMPTY);
            return;
        }
        st->model_top--;
        st->model_dirty = 1;
        st->lights_dirty = 1;
    }
}

/* N64 viewport (quarter pixels, 320x240) -> DS pixels (256x192). */
RSP_COLD static void viewport(RspState *st, const Vp_t *vp) {
    int x0 = (vp->vtrans[0] - vp->vscale[0]) / 4;
    int y0 = (vp->vtrans[1] - vp->vscale[1]) / 4;
    int w = 2 * vp->vscale[0] / 4;
    int h = 2 * vp->vscale[1] / 4;
    if (h < 0) h = -h;
    if (st->portal_rec) st->portal_w = (uint16_t)w, st->portal_h = (uint16_t)h;
    st->be->set_viewport(st->be->ctx, x0 * 256 / 320, y0 * 192 / 240, w * 256 / 320, h * 192 / 240);
}

RSP_COLD static void movemem(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t index = w0 & 0xFF;
#ifdef GEO_CACHE
    if (st->geo_rec) geo_rec_abort(); /* lights, viewport: not a block's */
#endif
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
            } else if (slot >= -2) { /* G_MVO_LOOKATX / G_MVO_LOOKATY (G_TEXTURE_GEN) */
                /* only a LookAt as guLookAt builds it: col = colc = (0, 0, 0) for X, (0, 0x80, 0) for Y. Anything else
                 * keeps the one before, as gfx_pc.c does: the N64 boot logo's gsSPLookAt(0x01002E50) reads past the
                 * end of nintendo_rogo_static (a bug of the original), so its Y was zero here and the logo's
                 * environment map lost the LookAt func_8002EABC sent just before. (gfx_pc.c also wants bytes 12-15
                 * zero: guLookAt leaves them unset, game-built LookAts can have garbage there.) */
                const Light_t *l = src;
                const uint8_t *b = src;
                uint8_t want = slot + 2 ? 0x80 : 0;
                if (b[0] == 0 && b[1] == want && b[2] == 0 && b[4] == 0 && b[5] == want && b[6] == 0) {
                    for (int k = 0; k < 3; k++) st->lookat[slot + 2][k] = l->dir[k];
                } else {
#ifdef RSP_GBI_AUDIT
                    AUD(LOOKAT_ODD), rsp_aud_last[0] = w1, rsp_aud_last[1] = (uint32_t)slot, memcpy(&rsp_aud_last[2], b, 8);
#endif
                }
            }
            break;
        }
        default:
#ifdef RSP_GBI_AUDIT
            rsp_aud[RSP_AUD_MV_OTHER] |= 1u << (index & 31); /* G_MV_* index bits */
#endif
            break;
    }
}

static void color8(uint32_t w1, uint8_t c[4]) {
    c[0] = (uint8_t)(w1 >> 24), c[1] = (uint8_t)(w1 >> 16), c[2] = (uint8_t)(w1 >> 8), c[3] = (uint8_t)w1;
}

/* G_MODIFYVTX: new texture coordinates for a loaded vertex (Ruto, shopkeepers, bosses). On the N64 they replace the
 * ones G_VTX already scaled (G_TEXTURE); every list that has the command uses the full scale, so they go in as is. */
RSP_COLD static void modify_vtx(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t i = (w0 & 0xFFFF) >> 1;
    if (i >= RSP_VTX_MAX || ((w0 >> 16) & 0xFF) != G_MWO_POINT_ST) {
        unknown(st, G_MODIFYVTX);
        return;
    }
#ifdef OBJ_CACHE
    if (st->vtx_lost[i >> 5] >> (i & 31) & 1) obj_lost(st);
#endif
    st->vtx[i].v.s = (int16_t)(w1 >> 16);
    st->vtx[i].v.t = (int16_t)w1;
    st->vtx[i].stamp = 0;
}

/* RDP and texture-related commands. Returns 0 if op is not one of them. */
static int rdp_cmd(RspState *st, uint8_t op, uint32_t w0, uint32_t w1) {
#ifdef GEO_CACHE
    if (st->geo_rec) geo_rec_rdp(op, w0, w1);
#endif
    if (op != G_SETTIMG && op != G_SETCIMG && op != G_SETZIMG && op != G_SETFILLCOLOR && op != G_SETFOGCOLOR) {
        if (++st->shade_stamp == 0) st->shade_stamp = 1; /* 0 marks freshly loaded vertices */
    }
    switch (op) {
        case G_MODIFYVTX: modify_vtx(st, w0, w1); break;
        case G_TEXTURE:
            if ((w0 >> 11) & 7) AUD(TEX_LEVEL);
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
#ifdef GEO_CACHE
            if (st->geo_rec) geo_rec_abort();
#endif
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
    if (!ge_cpu_clip || a > b || b >= RSP_VTX_MAX) {
        AUD(CULLDL_BAD);
        return 0;
    }
    flush_model(st);
#ifdef OBJ_CACHE
    for (uint32_t i = a; i <= b; i++)
        if (st->vtx_lost[i >> 5] >> (i & 31) & 1) obj_lost(st);
#endif
    int all = 31;
    for (uint32_t i = a; i <= b && all; i++) {
        int32_t c[4];
        ge_cpu_clip(&st->vtx[i].v, c);
        all &= (c[0] < -c[3]) | (c[0] > c[3]) << 1 | (c[1] < -c[3]) << 2 | (c[1] > c[3]) << 3 | (c[3] <= 0) << 4;
    }
    return all != 0;
}

/* G_BRANCH_Z (gsSPBranchLessZraw: G_RDPHALF_1 with the target, then the vertex and zval): goes on at the target,
 * without return, when the vertex's clip z is <= zval, compared as gfx_pc.c does. Room level of detail: in Death
 * Mountain Trail the ground and other near pieces are only behind these branches (the fall-through ends the list,
 * and the ground was never drawn). Clip coordinates here are the N64's times 2^(12 - MTX_GE_CLIP_SHIFT). Returns
 * where the decoder goes on. */
RSP_COLD static const Gfx *branch_z(RspState *st, const Gfx *pc, uint32_t w0, uint32_t w1) {
    const Gfx *half = pc - 2; /* the G_RDPHALF_1 just before */
    uint32_t i = (w0 & 0xFFF) >> 1;
    if (!ge_cpu_clip || i >= RSP_VTX_MAX || OPCODE(half->words.w0) != G_RDPHALF_1) {
        AUD(BRZ_BAD);
        return pc;
    }
    flush_model(st);
#ifdef OBJ_CACHE
    if (st->vtx_lost[i >> 5] >> (i & 31) & 1) obj_lost(st);
#endif
    int32_t c[4];
    ge_cpu_clip(&st->vtx[i].v, c);
    if ((int64_t)c[2] > (int64_t)(int32_t)w1 * (1 << (12 - MTX_GE_CLIP_SHIFT))) {
        AUD(BRZ_NOT);
        return pc;
    }
    AUD(BRZ_TAKEN);
    const Gfx *target = resolve(st, half->words.w1);
    return target ? target : pc;
}

int rsp_run(RspState *st, const Gfx *dl) {
    st->zseen_prev = st->zseen; /* one run per frame */
    st->bg_prev = st->bg_now, st->bg_now = 0, st->in_room = 0, st->in_sky = 0, st->room_seen = 0;
    st->zseen = 0, st->sky_layer = 0, st->ovl_layer = 0;
    st->fog_sent = 0;
    memset(st->lookat, 0, sizeof st->lookat); /* the LookAt does not carry over to the next frame (gfx_pc.c) */
    st->pend_n = 0;
    st->portal_addr = 0, st->portal_rec = 0;
    st->tri_fast = 0;
    st->geo_dyn = -1, st->geo_static = 0;
#ifdef OBJ_CACHE
    obj_lost_clear();
#endif
    AUD(FRAMES);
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
        if (budget == 0) {
            AUD(DL_LOOP);
            return RSP_ERR_LOOP;
        }
        uint32_t w0 = pc->words.w0, w1 = pc->words.w1;
        uint8_t op = OPCODE(w0);
        pc++;
        /* any command but these may change what draw_tri's flushes depend on */
        if (op != G_VTX && op != G_TRI1 && op != G_TRI2 && op != G_QUAD && op != G_DL && op != G_ENDDL) {
            st->tri_fast = 0;
#ifdef GEO_CACHE
            if (st->geo_resume) { /* after triangles drawn live (decals): a block may start here */
                const Gfx *np = geo_resume(st, pc - 1, stack, &depth);
                if (np != pc - 1) {
                    pc = np;
                    continue;
                }
            }
#endif
        }
        switch (op) {
            case G_VTX: {
#ifdef GEO_CACHE
                if (st->geo_rec) geo_rec_vtx(w0, w1);
#endif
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
#ifdef GEO_CACHE
                if (st->geo_rec) geo_rec_tri(st, w0, 0, pc - 1, stack, depth);
#endif
                PROF_BEGIN_F();
                tri_word(st, w0);
#ifdef OBJ_CACHE
                if (st->geo_rec) geo_rec_tri_done(st, pc, stack, depth);
#endif
                PROF_END_F(st, PROF_TRI);
                break;
            }
            case G_TRI2:
            case G_QUAD: {
#ifdef GEO_CACHE
                if (st->geo_rec) geo_rec_tri(st, w0, w1 | 0x80000000u, pc - 1, stack, depth);
#endif
                PROF_BEGIN_F();
                tri_word(st, w0);
                tri_word(st, w1);
#ifdef OBJ_CACHE
                if (st->geo_rec) geo_rec_tri_done(st, pc, stack, depth);
#endif
                PROF_END_F(st, PROF_TRI);
                break;
            }
            case G_MOVEWORD:
                moveword(st, w0, w1);
                break;
            case G_MTX: {
#ifdef GEO_CACHE
                /* a projection, or a seam over vertices loaded before the block */
                if (st->geo_rec) geo_rec_mtx(w0, w1);
#endif
                PROF_BEGIN();
                if (OPCODE(pc[-2].words.w0) != G_VTX) st->pend_n = 0; /* a seam: G_VTX, then G_MTX */
                matrix(st, w0, w1);
                PROF_END(st, PROF_MTX);
                break;
            }
            case G_POPMTX:
#ifdef GEO_CACHE
                if (st->geo_rec) geo_rec_pop();
#endif
                pop_matrix(st, w1);
                break;
            case G_GEOMETRYMODE:
#ifdef GEO_CACHE
                if (st->geo_rec) geo_rec_gm(w0, w1);
#endif
                st->geometry_mode = (st->geometry_mode & (w0 | 0xFF000000u)) | w1;
                break;
            case G_MOVEMEM:
                movemem(st, w0, w1);
                break;
            case G_DL: {
#ifdef GEO_CACHE
#ifdef OBJ_CACHE
                int stat = st->in_room ? GEO_STATIC(w1) : OBJ_STATIC(w1);
#else
                int stat = GEO_STATIC(w1);
#endif
                if (st->geo_rec && !stat) geo_rec_dyn(st, w0, w1, pc - 1, stack, depth); /* per-frame list: a barrier */
#endif
                const Gfx *target = resolve(st, w1);
                if (!target) break;
                if (((w0 >> 16) & 0xFF) == G_DL_PUSH) {
                    if (depth == RSP_DL_DEPTH) {
                        AUD(DL_OVERFLOW);
                        return RSP_ERR_DEPTH;
                    }
                    stack[depth++] = pc;
#ifdef RSP_GBI_AUDIT
                    if ((unsigned)depth > rsp_aud[RSP_AUD_DL_DEPTH_MAX]) rsp_aud[RSP_AUD_DL_DEPTH_MAX] = (unsigned)depth;
#endif
                }
                pc = target;
#ifdef GEO_CACHE
#ifdef OBJ_CACHE
                {
#else
                if (st->in_room) {
#endif
                    if (stat) {
                        st->geo_static |= 1u << depth;
                        if (!st->geo_rec) pc = geo_start(st, pc, stack, &depth);
                    } else {
                        st->geo_static &= ~(1u << depth);
                        if (st->geo_dyn < 0 && ((w0 >> 16) & 0xFF) == G_DL_PUSH &&
                            (st->geo_static >> (depth - 1) & 1))
                            st->geo_dyn = (int8_t)(depth - 1);
                    }
                }
#endif
                break;
            }
            case G_BRANCH_Z: {
#ifdef GEO_CACHE
                if (st->geo_rec) geo_end(st, pc - 1, stack, depth); /* the camera decides: a barrier */
                const Gfx *from = pc;
#endif
                pc = branch_z(st, pc, w0, w1);
#ifdef GEO_CACHE
                if (pc != from) { /* taken: the target's memory decides whether this list level is static */
                    if (GEO_STATIC(from[-2].words.w1)) st->geo_static |= 1u << depth;
                    else st->geo_static &= ~(1u << depth);
                }
                if (st->in_room) pc = geo_start(st, pc, stack, &depth);
#endif
                break;
            }
            case G_FILLRECT:
                rsp_draw_rect(st, w0, w1, -1, 0, 0, 0);
                break;
            case G_TEXRECT:
            case G_TEXRECTFLIP: {
                uint32_t h1 = pc[0].words.w1, h2 = pc[1].words.w1;
                pc += 2; /* RDPHALF_1, RDPHALF_2 */
                if (op == G_TEXRECTFLIP) AUD(TEXRECTFLIP);
                rsp_draw_rect(st, w0, w1, (int)((w1 >> 24) & 7), op == G_TEXRECTFLIP, h1, h2);
                break;
            }
            case 0x09: /* S2DEX G_BG_1CYC, G_BG_COPY: these numbers are unused in F3DEX2 */
            case 0x0A: {
#ifdef GEO_CACHE
                if (st->geo_rec) geo_rec_abort();
#endif
                /* behind the world (W <= 800), in front of the sky layers */
                AUD(BG);
                if (bg_rect_draw(st, resolve(st, w1), DEPTH_FAR_TOP - DEPTH_FAR_LAYERS * DEPTH_FAR_STEP)) st->bg_now = 1;
                break;
            }
            case 0x0B: /* S2DEX G_OBJ_RENDERMODE */
                AUD(S2DEX_RM);
                break;
            case G_LOAD_UCODE: /* the S2DEX switch around backgrounds */
                AUD(UCODE);
                break;
            case G_NOOP:
#ifdef GEO_CACHE
                if (st->geo_rec) geo_rec_abort();
#endif
                if ((w1 & 0xFFFFFFFEu) == 0x3D5E5200u) st->in_room = !(w1 & 1), st->room_seen |= st->in_room;
                if ((w1 & 0xFFFFFF00u) == 0x3D5E3D00u) {
                    st->in_sky = (w1 & 0xFF) == 1 || (w1 & 0xFF) == 2;
                    /* a pre-rendered room's skybox paints over the room geometry, like a background image */
                    if ((w1 & 0xFF) == 2 && st->room_seen) st->bg_now = 1;
                }
                break;
            case G_CULLDL:
#ifdef GEO_CACHE
                if (st->geo_rec) geo_end(st, pc - 1, stack, depth); /* the camera decides: a barrier */
                if (!cull_dl(st, w0, w1)) {
                    if (st->in_room) pc = geo_start(st, pc, stack, &depth);
                    break;
                }
#else
                if (!cull_dl(st, w0, w1)) break;
#endif
                AUD(CULLDL_CULLED);
                /* fall through: off screen, end this display list */
            case G_ENDDL:
#ifdef GEO_CACHE
                if (st->geo_rec && depth <= st->geo_d0) geo_end(st, pc - 1, stack, depth);
#endif
                if (depth == 0) return RSP_OK;
                pc = stack[--depth];
#ifdef GEO_CACHE
                if (depth == st->geo_dyn) {
                    st->geo_dyn = -1;
#ifndef OBJ_CACHE
                    if (st->in_room)
#endif
                        pc = geo_start(st, pc, stack, &depth);
                }
#endif
                break;
            default:
                if (!rdp_cmd(st, op, w0, w1)) {
                    if (!ignored(op)) unknown(st, op);
#ifdef RSP_GBI_AUDIT
                    aud_op(op, w0, w1);
#endif
                }
                break;
        }
    }
}
