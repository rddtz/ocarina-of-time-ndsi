#ifndef RSP_DECODE_H
#define RSP_DECODE_H

#include <stdint.h>
#include "n64_gbi.h"
#include "ge_backend.h"
#include "rdp_tex.h"
#include "rsp_cc.h"

#ifdef DSI_DIAG /* hardware test builds: where the ARM9 is (dsi/src/dsi_platform.c dsi_diag_vblank) */
extern volatile unsigned char gDsiStage;
#define DSI_STAGE(n) (gDsiStage = (n))
#else
#define DSI_STAGE(n) ((void)0)
#endif

#define RSP_VTX_MAX 64
#define RSP_DL_DEPTH 10
#define RSP_MTX_DEPTH 10
#define RSP_LIGHTS_MAX 7

#define RSP_MAX_COMMANDS (1u << 20) /* per rsp_run; guards malformed lists */

enum { RSP_OK = 0, RSP_ERR_DEPTH, RSP_ERR_LOOP };

/* -DRSP_GBI_AUDIT counters (rsp_decode.c rsp_aud, names in rsp_aud_name) */
enum {
    RSP_AUD_SCISSOR, RSP_AUD_PRIMDEPTH, RSP_AUD_BLENDCOLOR, RSP_AUD_ZSPRIM, RSP_AUD_FLAT,
    RSP_AUD_MW_OTHER, RSP_AUD_MV_OTHER, RSP_AUD_LOOKAT_ODD, RSP_AUD_DL_DEPTH_MAX, RSP_AUD_DL_OVERFLOW,
    RSP_AUD_DL_LOOP, RSP_AUD_MTX_PUSH_FULL, RSP_AUD_MTX_POP_EMPTY, RSP_AUD_CULLDL_BAD, RSP_AUD_CULLDL_CULLED,
    RSP_AUD_BRZ_TAKEN, RSP_AUD_BRZ_NOT, RSP_AUD_BRZ_BAD, RSP_AUD_UCODE, RSP_AUD_S2DEX_RM,
    RSP_AUD_BG, RSP_AUD_TEXRECTFLIP, RSP_AUD_TEX_LEVEL, RSP_AUD_UNKNOWN, RSP_AUD_TRI_OOB,
    RSP_AUD_BAD_ADDR, RSP_AUD_NOSHADE, RSP_AUD_FRAMES, RSP_AUD_N
};

/* Maps a display-list address word to a pointer; NULL if unresolvable. */
typedef void *(*RspResolve)(uint32_t w1, const uintptr_t seg[16]);

enum { PROF_VTX, PROF_TRI, PROF_TEX, PROF_MTX, PROF_DL, PROF_SHADE, PROF_GE, PROF_N };
/* optional cycle clock for profiling (DSi build: a hardware timer); NULL = off */
extern uint32_t (*rsp_prof_clock)(void);

typedef struct {
    uint32_t prof[PROF_N];
    uint32_t shades, vtx_loaded, prog_compiles;
    uint32_t tris, tris_oob, mtx_pop_empty, unknown_ops, bad_addr;
    uint8_t unknown_seen[32]; /* bitmap of unknown opcodes, one warning each */
} RspCounters;

typedef struct {
    GeVtx v;
    int8_t nx, ny, nz; /* normal, valid when lighting was on at load time */
    GeVtx shaded;      /* v after the combiner and texture coordinates, valid while stamp == shade_stamp */
    uint32_t stamp;
} RspVtx;

typedef struct {
    uint8_t col[3];
    int8_t dir[3];
} RspLight;

/* slot[0..count-1] are directional lights, slot[count] is the ambient,
 * as F3DEX2 lays them out (G_MV_LIGHT offset / 24 - 2). */
typedef struct {
    RspLight slot[RSP_LIGHTS_MAX + 1];
    int count;
} RspLights;

struct TexCache;

typedef struct {
    const GeBackend *be;
    RspResolve resolve;
    uintptr_t seg[16];
    RspVtx vtx[RSP_VTX_MAX];
    uint32_t geometry_mode;
    int32_t proj[16];                 /* s15.16 */
    int32_t model[RSP_MTX_DEPTH][16]; /* s15.16 */
    int model_top;
    int model_dirty;
    int poly_sent;               /* cull | alpha << 2 | fog << 7 last given to set_poly */
    int tri_fast;                /* draw_tri: flushes hold for the next triangle: 1, 2 + alpha */
    int depth_mode_sent;         /* GE_DEPTH_* and layer last given to set_depth (flush_depth) */
    int32_t depth_sent;
    int zseen, zseen_prev, sky_layer, ovl_layer; /* no-z depth layers this frame */
    int32_t sky_top; /* W of the first FAR layer; lower once the sky went through the GE (SKY_DIRECT) */
    RspLights lights;
    int32_t light_coeff[RSP_LIGHTS_MAX][3]; /* Q12 light dirs in model space */
    int lights_dirty;
    RdpTex rdp;
    uint8_t tex_on, tex_tile;
    uint8_t draw_tile;           /* the tile triangles sample (draw_tile()), set with the combiner program */
    uint16_t tex_sc, tex_tc;     /* G_TEXTURE scale, 0.16 */
    uint32_t other_h;            /* G_SETOTHERMODE_H word */
    uint32_t other_l;            /* G_SETOTHERMODE_L word (render mode, alpha compare, z source) */
    uint8_t prim[4], env[4], fill[4], prim_lod;
    uint64_t combine;            /* G_SETCOMBINE: (w0 & 0xFFFFFF) << 32 | w1 */
    int tex_dirty;
    uint8_t tex_missing;         /* the texture the triangles need failed to load this frame: skip them */
    uint8_t tex_baked;           /* the bound texture is a tri_bake result (depends on prim/env) */
    uint8_t tp_on, tp_alpha;     /* two texels mixed by a factor: 1 two passes (pass 2 alpha), 2 / 3 one texel */
    /* less detail when the GE's memory fills up (gfx_nds.c load_level) */
    uint8_t one_pass;            /* tp_on 2 or 3 instead of 1 */
    uint16_t fade_step;          /* alpha levels per band of a fading triangle (rsp_fade_tri) */
    const GeTex *tp_tex0, *tp_tex1;
    uint32_t shade_stamp;        /* bumped by any state change that affects shaded vertices */
    CcProg prog;                 /* combiner compiled for the current state */
    uint32_t prog_stamp;
    uint64_t prog_combine;       /* inputs prog was compiled from */
    uint32_t prog_prim, prog_env; /* rgba words */
    uint8_t prog_lod, prog_two, prog_valid;
    uint32_t cimg, zimg;         /* G_SETCIMG / G_SETZIMG addresses as given */
    struct TexCache *tcache;     /* NULL: no textures, no combiner (M1a) */
    const GeTex *tex_bound;
    GeTex tex_white;
    uint32_t cc_memo_in, cc_memo_out, cc_memo_stamp; /* last shade -> combiner result (shade_vtx) */
    int cc_memo_valid; /* an A5I3 texture read for alpha only: bound with the white palette */
    int tex_bound_valid;
    uint8_t fog_color[4];        /* G_SETFOGCOLOR */
    int16_t fog_fm, fog_fo;      /* G_MW_FOG: alpha = ndc_z * fm + fo */
    int fog_sent;                /* the frame's fog went to the backend (first fogged triangle) */
    uint8_t in_room;             /* inside the room geometry (z_room.c G_NOOP tags 0x3D5E5200 / 01) */
    uint8_t in_sky;              /* inside a skybox (z_vr_box_draw.c G_NOOP tags 0x3D5E3D01 sky, 02 pre-rendered room) */
    uint8_t room_seen;           /* a room was drawn this frame (its begin tag) */
    uint8_t bg_now, bg_prev;     /* a pre-rendered background was drawn this frame / the last one */
    /* framebuffer capture (PreRender fbufSave): rects textured from [cap_addr, + cap_bytes) sample cap_tex,
     * the captured 256x192 frame, instead; cap_tex NULL drops them. cap_rects counts them. */
    const uint8_t *cap_addr;
    uint32_t cap_bytes, cap_rects;
    const GeTex *cap_tex;
    /* off-screen target (G_SETCIMG narrower than the screen: the pause screen's Link preview, rsp_portal.c):
     * its triangles are kept by the backend, drawn where triangles textured from [portal_addr, +w*h*2) are */
    const uint8_t *portal_addr;
    uint16_t portal_w, portal_h;
    uint8_t portal_rec, portal_drawn;
    RspCounters cnt;
    uint8_t pend_lo, pend_n;     /* the slots of the last G_VTX (skeleton seams, rsp_rebase.c) */
    int8_t lookat[2][3];         /* G_MV_LOOKATX / Y directions (G_TEXTURE_GEN), 0 until the game loads one; last:
                                  * the hot fields keep their offsets */
    /* static geometry cache (geo_cache.c); geo_rec first: geo_cache.c keys blocks on the fields before it */
    uint8_t geo_rec;             /* recording a block */
    uint8_t geo_on;              /* the cache is set up */
    int8_t geo_dyn;              /* depth a call into a per-frame list returns to (a start point), -1 none */
    int8_t geo_d0;               /* recording: the depth the block began at */
    uint8_t geo_resume;          /* triangles were drawn live: the next state command may start a block */
    uint32_t geo_static;         /* bit d: the display list at depth d is in static memory */
    /* object cache (obj_cache.c) */
    uint8_t obj_on;
    uint8_t lod_px;              /* small far objects: vertices this many pixels apart become one, 0 off */
    uint8_t load_dep;            /* RSP_DEP_*: what was drawn depends on these */
#define RSP_DEP_FADE 1 /* fade_step */
#define RSP_DEP_TWO 2  /* one_pass */
    uint32_t vtx_lost[2];        /* vertex slots a replayed block loaded: not in vtx[] (obj_lost) */
} RspState;

void rsp_init(RspState *st, const GeBackend *be, RspResolve resolve);
int rsp_run(RspState *st, const Gfx *dl);
void rsp_set_tex_cache(RspState *st, struct TexCache *c);
void *rsp_resolve_simple(uint32_t w1, const uintptr_t seg[16]);
void *rsp_resolve_dsi(uint32_t w1, const uintptr_t seg[16]);
/* rsp_decode.c: a G_VTX from a resolved address */
void rsp_load_vertices_at(RspState *st, uint32_t w0, const Vtx *src);
/* rsp_portal.c */
void rsp_portal_cimg(RspState *st, uint32_t w0, uint32_t w1);
int rsp_portal_hit(const RspState *st);
void rsp_portal_draw(RspState *st, uint32_t a, uint32_t b, uint32_t c);

#endif
