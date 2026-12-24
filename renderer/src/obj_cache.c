/*
 * Object geometry cache (OBJ_CACHE): the display lists of actors (skeleton limbs, props: static lists in segments
 * 2-6, outside the room) translated once into GE commands and sent again by DMA, under this frame's matrices.
 *
 * Unlike a room block (geo_cache.c), which holds its matrix and its colors, an object block leaves out what an
 * actor changes from frame to frame:
 * - matrices: vertices keep their model coordinates and follow an MTX_RESTORE of a matrix stack slot; the block's
 *   matrices (the one it starts under, its own G_MTX: skeleton seams join vertices of two limbs) are loaded into
 *   the slots before each replay, so the GE does the seams too (rsp_rebase.c does them on the live path);
 * - lights: lit vertices are NORMAL commands, colored by the GE's four lights. The combiner must be affine in the
 *   shade color, out = k * shade + b: k is the diffuse material, k * ambient + b the emission (patched when the
 *   ambient changes). Other combiners, or more than four lights: colors made by the CPU at each replay.
 *
 * Short per-frame lists that only set registers (an NPC's clothes colors: gSPSegment 8, 9; the cull mode: C) are
 * part of the block, which holds for the commands they had.
 *
 * A block is found by its address and by the state it reads before writing it (tracked while recording: register
 * groups, mode bits, segments), and leaves only the registers it wrote. Vertex slots it loaded are "lost": loaded
 * again if a triangle outside the block uses one (obj_lost). Triangles that depend on the camera (decals, no-z
 * layers, G_TEXTURE_GEN) stay live: a block ends after its last triangle before them.
 */
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "rsp_priv.h"
#include "geo_cache.h"
#include "ge_nds.h"
#include "tex_cache.h"
#include "tex_pack.h"
#include "mtx_convert.h"
#include "rsp_fog.h"
#include "rsp_rebase.h"
#include "rsp_light.h"
#include "rdp_tex.h"

#ifdef OBJ_CACHE

#ifdef OBJ_ROOM
#define OBJ_ARENA_BYTES (1536u * 1024u)
#else
#define OBJ_ARENA_BYTES (768u * 1024u)
#endif
#define OBJ_MIN_FREE (96u * 1024u) /* a recording starts only with this much room */
#define OBJ_PCS 2048               /* start points known (power of two) */
#define OBJ_VARIANTS 12            /* entry states kept per start point */
#define OBJ_TEX 24
#define OBJ_MTX 8    /* matrices per block, GE stack slots 1.. */
#define OBJ_MATS 16  /* GE materials per block */
#define OBJ_PROGS 16 /* combiners of CPU-lit vertices */
#define OBJ_CLIT 1024
#define OBJ_VLOADS 128
#define OBJ_TLUTS 4
#define OBJ_IDS 128
#define OBJ_INCS 6
#define OBJ_INC_CMDS 24 /* commands of the per-frame lists in a block, in all */
#ifndef OBJ_REC_FRAME
#define OBJ_REC_FRAME 6 /* recordings per frame: new objects are spread over a few */
#endif
#ifndef OBJ_REC_LOD
#define OBJ_REC_LOD 4 /* the same for blocks known in another lod */
#endif
#ifndef OBJ_STREAK
#define OBJ_STREAK 3    /* recorded in this many frames running: drawn live for OBJ_REST frames */
#endif
#define OBJ_REST 30
#define OBJ_LIGHTS 4

#define GX(id) (*(volatile uint32_t *)(0x04000400 + (id) * 4))
enum { GX_MTX_MODE = 0x10, GX_MTX_STORE = 0x13, GX_MTX_RESTORE = 0x14, GX_MTX_IDENTITY = 0x15, GX_MTX_LOAD_4x4 = 0x16,
       GX_MTX_LOAD_4x3 = 0x17, GX_COLOR = 0x20, GX_NORMAL = 0x21, GX_TEXCOORD = 0x22, GX_VTX_16 = 0x23,
       GX_VTX_DIFF = 0x28, GX_POLYGON_ATTR = 0x29, GX_TEXIMAGE = 0x2A, GX_PLTT = 0x2B, GX_DIF_AMB = 0x30,
       GX_SPE_EMI = 0x31, GX_LIGHT_VECTOR = 0x32, GX_LIGHT_COLOR = 0x33, GX_BEGIN = 0x40 };

/* register groups: 0-7 tile i's parameters, 8-15 its size, then these */
enum { OG_IMG = 16, OG_COMB, OG_PRIM, OG_ENV, OG_TEX, OG_LOAD0, OG_LOAD1, OG_TLUT, OG_N };
#define G(g) (1u << (g))
typedef struct {
    uint16_t off, n; /* halfwords */
} Span;
#define SPAN(f, g) {offsetof(RspState, f), (offsetof(RspState, g) - offsetof(RspState, f)) / 2}
#define SPANF(f) {offsetof(RspState, f), sizeof(((RspState *)0)->f) / 2}
static Span group_span(int g) {
    if (g < 16) {
        uint16_t o = (uint16_t)(offsetof(RspState, rdp.tile) + (unsigned)(g & 7) * sizeof(RdpTile));
        Span a = {o, offsetof(RdpTile, uls) / 2};
        Span b = {(uint16_t)(o + offsetof(RdpTile, uls)), (sizeof(RdpTile) - offsetof(RdpTile, uls)) / 2};
        return g < 8 ? a : b;
    }
    static const Span s[] = {
        [OG_IMG - 16] = SPAN(rdp.img, rdp.tile), [OG_COMB - 16] = SPANF(combine), [OG_PRIM - 16] = SPANF(prim),
        [OG_ENV - 16] = SPANF(env), [OG_TEX - 16] = {0, 0}, [OG_LOAD0 - 16] = SPANF(rdp.loaded[0]),
        [OG_LOAD1 - 16] = SPANF(rdp.loaded[1]), [OG_TLUT - 16] = SPANF(rdp.tlut_load),
    };
    return s[g - 16];
}

typedef struct {
    uint32_t w1;
} ObjMtx;
typedef struct {
    uint16_t emi;    /* word offset of its SPE_EMI parameter */
    uint8_t k[3], b[3];
} ObjMat;
typedef struct { /* a vertex color made by the CPU: normal and alpha, program, matrix */
    uint16_t off;
    uint8_t prog, mtx;
    uint32_t src;
} ObjLit;
typedef struct {
    uint32_t w0;
    const void *src;
} ObjVload;
#define VLOAD_ST (1u << 29) /* w0: not a load but a G_MODIFYVTX, src: its texture coordinates */
typedef struct {
    const uint8_t *src;
    uint16_t dest, count;
} ObjTlut;
typedef struct { /* a per-frame list in the block: n words at w1 */
    uint32_t w1, n;
} ObjInc;

typedef struct ObjBlock {
    struct ObjBlock *next;
    const Gfx *end_pc;
    uint32_t *words;
    uint32_t words_n, tris;
    /* key: mode bits read before written, segments, register groups */
    uint32_t gm_rd, gm_val, oh_rd, oh_val, ol_rd, ol_val;
    uint16_t seg_rd, fade_step; /* fade_step, one_pass: keyed when load_dep says so */
    uint8_t load_dep, one_pass, lod; /* lod: vertices merged in cells of 1 << lod units, 0 not */
    uint8_t lights_max, prim_lod_rd, prim_lod;
    uint8_t segs_n, key_n, post_n; /* spans */
    uint8_t incs_n;
    ObjInc incs[OBJ_INCS];
    uint32_t *inc_words;
    /* left behind */
    uint32_t gm_wr, gm_post, oh_wr, oh_post, ol_wr, ol_post;
    uint32_t wr;
    uint32_t tex_post[2];
    uint32_t key_tex[2];
    uint8_t tex_rd, prim_lod_post;
    uint8_t fog, lit, frames_n, tex_n, mtx_n, mtx_ops, mats_n, ids_n, progs_n, vloads_n, tluts_n;
    uint16_t clit_n;
    uint8_t amb[3], amb_ok;
    uint64_t vtx_mask;
    uintptr_t lo, hi; /* source bytes: a DMA over them drops the block */
    const Gfx *frames[RSP_DL_DEPTH];
    TexEntry *tex[OBJ_TEX];
    uint32_t tex_gen[OBJ_TEX];
    ObjMtx mtx[OBJ_MTX];
    ObjMat mats[OBJ_MATS];
    ObjTlut tluts[OBJ_TLUTS];
    /* after the block in the arena */
    uint32_t *segs;
    uint16_t *key, *post; /* {off, n, halfwords...} */
    uint16_t *ids;
    ObjLit *clit;
    CcProg *progs;
    ObjVload *vloads;
} ObjBlock;

typedef struct {
    const Gfx *pc;
    ObjBlock *first;
    uint32_t skip_until, rec_frame;
    uint16_t recs, hits, streak;
    uint16_t lod_r;   /* the farthest vertex coordinate, 0 not known: how near the object comes */
    uint32_t lod_w1;  /* the matrix of its first triangle, 0 the one at its start */
} ObjPc;

static uint8_t *sArena, *sHead, *sEnd;
static ObjPc *sPcs;
static unsigned sPcsN;
static RspState *sSt;
static const GeBackend *sReal;
static GeBackend sObjBe;
static uintptr_t sLo, sHi; /* all blocks' sources */
unsigned obj_stats[12]; /* replays, triangles, recorded, not kept, drops, texture misses, lost vertices, CPU-lit, emission
                         * patches, light loads, aborts */

/* ---- recording state: one block at a time ---- */
typedef struct {
    int32_t m[16];
} Mtx32;
typedef struct {
    int16_t x, y, z;
    uint8_t mtx, lit;
    int8_t n[3];
} RecVtx;

typedef struct { /* what a block leaves behind, taken after each triangle */
    uint32_t words_n, tris;
    const Gfx *end_pc;
    const Gfx *frames[RSP_DL_DEPTH];
    int depth;
    uint32_t gm_wr, gm, oh_wr, oh, ol_wr, ol, wr;
    uint64_t vtx_mask;
    int vloads_n, tluts_n, mtx_ops;
    uint32_t tex[2];
    uint8_t lod;
    uint8_t regs[offsetof(RspState, tex_dirty) - offsetof(RspState, rdp)];
} Snap;

static struct {
    ObjPc *e;
    const Gfx *pc;
    uint8_t dep_was, lod;
    int lod_mtx; /* matrix of the first triangle + 1 */
    uint32_t lod_r;
    int d0, fog_was, dead, cpu_lit;
    uint32_t tris0;
    uint32_t degraded;
    uint32_t *w, *w_end, *words;
    uint32_t *hdr;
    int hdr_n;
    /* reads and writes */
    uint32_t rd, wr, gm_rd, gm_wr, oh_rd, oh_wr, ol_rd, ol_wr;
    uint32_t tluts_w; /* palette slices loaded */
    uint16_t seg_rd;
    int rd_dirty, prim_lod_rd;
    int mtx_addr; /* the next address is a matrix's or a per-frame list's */
    int incs_n, inc_words_n;
    ObjInc incs[OBJ_INCS];
    uint32_t inc_words[OBJ_INC_CMDS * 2];
    uint32_t g_gm, g_oh, g_ol; /* values at the start */
    uint32_t seg0[16], tex0[2];
    uint8_t lod0;
    uint8_t regs0[offsetof(RspState, tex_dirty) - offsetof(RspState, rdp)];
    /* GE state sent */
    int cur_mtx, cur_mat, attr_new, tex_new, pos_ok;
    uint32_t attr, texparam, pltt, tex_fmt, last_col, last_tc;
    int last_col_kind; /* 0 none, 1 color, 2 normal */
    int16_t px, py, pz;
    int cull, alpha, poly_fog, poly_equal;
    int prev[3];
    uint64_t vtx;
    RecVtx v[RSP_VTX_MAX];
    int mtx_n, mtx_cur; /* mtx_cur: the matrix loads happen under */
    ObjMtx mtx[OBJ_MTX];
    Mtx32 mv[OBJ_MTX + 1];
    int mats_n;
    ObjMat mats[OBJ_MATS];
    int ids_n;
    uint16_t ids[OBJ_IDS];
    int progs_n;
    CcProg progs[OBJ_PROGS];
    uint32_t prog_stamp;
    int prog_kind, prog_mat, prog_ix; /* the current program: 1 GE material prog_mat, 0 CPU prog_ix */
    int clit_n;
    ObjLit clit[OBJ_CLIT];
    int vloads_n;
    ObjVload vloads[OBJ_VLOADS];
    int tluts_n;
    ObjTlut tluts[OBJ_TLUTS];
    TexEntry *tex[OBJ_TEX];
    uintptr_t lo, hi;
    uint8_t lit;
    Snap snap;
} R;

#define REGS0 offsetof(RspState, rdp)
/* G_TEXTURE's registers as two words */
#define TEXW(p, o) \
    ((o)[0] = (uint32_t)(p)->tex_on | (uint32_t)(p)->tex_tile << 8, (o)[1] = (uint32_t)(p)->tex_sc | (uint32_t)(p)->tex_tc << 16)

typedef struct {
    const ObjBlock *b;
    const uint32_t *mw[OBJ_MTX]; /* its matrices, in the frame's memory */
    Mtx32 m0;                    /* the one at its start */
} ObjLost;
static ObjLost sLost[16]; /* blocks whose vertex loads were skipped, oldest first */
static int sLostN;
static uint32_t sRecFrame, sRecCount;
#define OBJ_VOLATILE 16
static struct {
    uintptr_t lo, hi;
} sVolatile[OBJ_VOLATILE];
static RspLights sGeLights; /* the lights the GE holds */
static int sGeLightsOk;

static uint32_t frame_now(void) {
    return sSt->tcache->frame;
}

void obj_lost_clear(void) {
    sSt->vtx_lost[0] = sSt->vtx_lost[1] = 0, sLostN = 0;
}

static void drop_all(void) {
    ge_nds_dma_wait();
    if (sSt->vtx_lost[0] | sSt->vtx_lost[1]) obj_lost(sSt);
    memset(sPcs, 0, sizeof *sPcs * OBJ_PCS);
    sPcsN = 0;
    sHead = sArena;
    sLo = ~(uintptr_t)0, sHi = 0;
    obj_stats[4]++;
}

void obj_init(RspState *st, const GeBackend *real) {
    sSt = st, sReal = real;
    sArena = malloc(OBJ_ARENA_BYTES);
    sPcs = malloc(sizeof *sPcs * OBJ_PCS);
    if (!sArena || !sPcs) return;
    sEnd = sArena + OBJ_ARENA_BYTES;
    drop_all();
    st->obj_on = 1;
}

/* the game rewrote [lo, hi): the blocks made from it go (their arena space with the next drop_all) */
void obj_invalidate_range(uintptr_t lo, uintptr_t hi) {
    for (int i = 0; i < OBJ_VOLATILE; i++)
        if (sVolatile[i].lo < hi && lo < sVolatile[i].hi) sVolatile[i].lo = sVolatile[i].hi = 0;
    if (!sSt || !sSt->obj_on || lo >= sHi || hi <= sLo) return;
    for (int i = 0; i < OBJ_PCS; i++) {
        ObjPc *e = &sPcs[i];
        if (!e->pc) continue;
        if ((uintptr_t)e->pc >= lo && (uintptr_t)e->pc < hi) e->skip_until = 0, e->recs = e->hits = 0;
        for (ObjBlock **p = &e->first; *p;) {
            if ((*p)->lo < hi && lo < (*p)->hi) *p = (*p)->next;
            else p = &(*p)->next;
        }
    }
    obj_lost_clear(); /* between frames: nothing uses them any more */
}

/* the game rewrites the vertices in [lo, hi) as it runs (six actors fade theirs by alpha): drawn live from now on,
 * until something else is loaded there */
void obj_volatile_range(uintptr_t lo, uintptr_t hi) {
    static int next;
    for (int i = 0; i < OBJ_VOLATILE; i++)
        if (sVolatile[i].lo <= lo && hi <= sVolatile[i].hi) return;
    obj_invalidate_range(lo, hi);
    sVolatile[next].lo = lo, sVolatile[next].hi = hi;
    next = (next + 1) % OBJ_VOLATILE;
}

static int is_volatile(uintptr_t lo, uintptr_t hi) {
    for (int i = 0; i < OBJ_VOLATILE; i++)
        if (sVolatile[i].lo < hi && lo < sVolatile[i].hi) return 1;
    return 0;
}

static ObjPc *pc_find(const Gfx *pc) {
    unsigned h = ((uintptr_t)pc >> 3) * 2654435761u >> 21;
    for (;; h = (h + 1) & (OBJ_PCS - 1)) {
        ObjPc *e = &sPcs[h];
        if (e->pc == pc) return e;
        if (!e->pc) {
            if (sPcsN >= OBJ_PCS * 3 / 4) return 0;
            sPcsN++;
            e->pc = pc;
            return e;
        }
    }
}

/* ---- GE words ---- */

static uint32_t *take(uint32_t n) {
    if (R.w + n > R.w_end) {
        R.dead = 1;
        return 0;
    }
    uint32_t *q = R.w;
    R.w += n;
    return q;
}

/* one command, four to a header word; returns its first parameter */
static uint32_t *cmd(uint32_t id, uint32_t n) {
    if (R.hdr_n == 4) {
        uint32_t *h = take(1);
        if (!h) return 0;
        *h = 0, R.hdr = h, R.hdr_n = 0;
    }
    uint32_t *q = take(n);
    if (!q) return 0;
    *R.hdr |= id << (8 * R.hdr_n++);
    return q;
}

static void cmd1(uint32_t id, uint32_t p) {
    uint32_t *q = cmd(id, 1);
    if (q) *q = p;
}

/* ---- matrices ---- */

/* rows 0-2 brought to unit length: normals and lights meet in world space. One reciprocal per row length (a
 * skeleton has one), within 1/256 */
static void unit_rows(const int32_t m[16], int32_t o[9]) {
    static int64_t sLen;
    static int32_t sInv;
    static int sSh;
    for (int i = 0; i < 3; i++) {
        const int32_t *r = &m[i * 4];
        int64_t l = (int64_t)r[0] * r[0] + (int64_t)r[1] * r[1] + (int64_t)r[2] * r[2];
        int64_t d = l - sLen;
        if (d < 0) d = -d;
        if (!l) {
            o[i * 3] = o[i * 3 + 1] = o[i * 3 + 2] = 0;
            continue;
        }
        if (d > sLen >> 7) {
            /* len = sqrt(l) with 15-16 bits, inv = 2^28 / len: r * inv >> sSh in 1.12 */
            int s = 0;
            while (l >> (2 * s) >= (int64_t)1 << 32) s++;
            while (s <= 0 && s > -16 && l << (-2 * s) < (int64_t)1 << 30) s--;
            uint32_t v = (uint32_t)(s >= 0 ? l >> (2 * s) : l << (-2 * s)), q = 0;
            for (uint32_t bit = 1u << 15; bit; bit >>= 1)
                if ((q | bit) * (q | bit) <= v) q |= bit; /* len = q * 2^s */
            sInv = (int32_t)((1u << 28) / q), sSh = 16 + s, sLen = l;
        }
        for (int j = 0; j < 3; j++) o[i * 3 + j] = (int32_t)(((int64_t)r[j] * sInv) >> sSh);
    }
}

static void send_mtx(const int32_t m[16], int slot, int lit) {
    if (lit) {
        int32_t u[9];
        unit_rows(m, u);
        GX(GX_MTX_MODE) = 2;
        for (int i = 0; i < 9; i++) GX(GX_MTX_LOAD_4x3) = (uint32_t)u[i];
        for (int i = 0; i < 3; i++) GX(GX_MTX_LOAD_4x3) = 0;
    }
    GX(GX_MTX_MODE) = 1; /* the position matrix only: the vector matrix keeps the unit rows */
    int32_t big = 0;
    for (int i = 0; i < 12; i++) big |= m[i] ^ (m[i] >> 31);
    if (!(big >> 26)) {
        for (int i = 0; i < 12; i++) GX(GX_MTX_LOAD_4x4) = (uint32_t)(m[i] << 4);
        for (int i = 12; i < 16; i++) GX(GX_MTX_LOAD_4x4) = (uint32_t)((m[i] + (1 << 7)) >> 8);
    } else {
        int32_t g[16];
        mtx_ge_model(m, g);
        for (int i = 0; i < 16; i++) GX(GX_MTX_LOAD_4x4) = (uint32_t)g[i];
    }
    GX(GX_MTX_STORE) = (uint32_t)slot;
}
_Static_assert(MTX_GE_VTX_SHIFT == 12 && MTX_GE_CLIP_SHIFT == 4, "send_mtx shifts");

/* ---- lights ---- */

static int lights_eq(const RspLights *a, const RspLights *b) {
    return a->count == b->count && !memcmp(a->slot, b->slot, sizeof(RspLight) * (unsigned)a->count);
}

static uint32_t c5(unsigned v) {
    v = (v + 4) >> 3;
    return v > 31 ? 31 : v;
}

static void send_lights(const RspLights *l) {
    if (sGeLightsOk && lights_eq(l, &sGeLights)) return;
    obj_stats[9]++;
    GX(GX_MTX_MODE) = 2;
    GX(GX_MTX_IDENTITY) = 0; /* LIGHT_VECTOR goes through the vector matrix: the directions are world space */
    for (int i = 0; i < OBJ_LIGHTS; i++) {
        uint32_t id = (uint32_t)i << 30;
        if (i >= l->count) {
            GX(GX_LIGHT_COLOR) = id;
            continue;
        }
        const int8_t *d = l->slot[i].dir;
        int32_t q = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * 16, len = 0;
        for (int32_t bit = 512; bit; bit >>= 1)
            if ((len | bit) * (len | bit) <= q) len |= bit; /* length * 4, up to 888 */
        if (!len) len = 1;
        uint32_t v = 0;
        for (int j = 0; j < 3; j++) {
            int32_t c = -d[j] * 4 * 511 / len; /* the GE wants the direction the light travels */
            v |= ((uint32_t)c & 0x3FF) << (10 * j);
        }
        GX(GX_LIGHT_VECTOR) = id | v;
        const uint8_t *c = l->slot[i].col;
        GX(GX_LIGHT_COLOR) = id | c5(c[0]) | c5(c[1]) << 5 | c5(c[2]) << 10;
    }
    memcpy(&sGeLights, l, sizeof sGeLights), sGeLightsOk = 1;
}

/* the emission of a material under an ambient light: k * ambient + b, rounded (each light's term truncates) */
static uint32_t emission(const ObjMat *m, const uint8_t amb[3]) {
    uint32_t w = 0;
    for (int j = 0; j < 3; j++) w |= c5((unsigned)(m->k[j] * amb[j] + 127) / 255 + m->b[j]) << (16 + 5 * j);
    return w;
}

static uint32_t rgb15(uint32_t c) {
    return (c >> 3 & 0x1F) | (c >> 6 & 0x3E0) | (c >> 9 & 0x7C00);
}

/* colors of the CPU-lit vertices, as geo_cache.c relights a block */
static void light_clit(RspState *st, uint32_t *words, const ObjLit *lit, int n, CcProg *progs, const Mtx32 *const *mv,
                       int mtx_n) {
    static int32_t coeff[OBJ_MTX + 1][RSP_LIGHTS_MAX][3];
    uint32_t have = 0;
    (void)mtx_n;
    static uint32_t ckey[256], ccol[256], cgen[256], gen;
    if (++gen == 0) memset(cgen, 0, sizeof cgen), gen = 1;
    for (int i = 0; i < n; i++) {
        const ObjLit *l = &lit[i];
        uint32_t tag = (uint32_t)l->prog << 4 | l->mtx;
        unsigned h = ((l->src ^ tag * 0x9E3779B1u) * 2654435761u) >> 24;
        if (cgen[h] != gen || ckey[h] != l->src || ccol[h] >> 16 != tag) {
            if (!(have >> l->mtx & 1)) light_prepare(&st->lights, mv[l->mtx]->m, coeff[l->mtx]), have |= 1u << l->mtx;
            uint8_t rgb[3];
            light_vertex(&st->lights, coeff[l->mtx], (int8_t)l->src, (int8_t)(l->src >> 8), (int8_t)(l->src >> 16), rgb);
            uint32_t in = (uint32_t)rgb[0] | (uint32_t)rgb[1] << 8 | (uint32_t)rgb[2] << 16 | (l->src & 0xFF000000u);
            cgen[h] = gen, ckey[h] = l->src;
            ccol[h] = tag << 16 | rgb15(cc_run_word(&progs[l->prog], in));
        }
        words[l->off] = ccol[h] & 0xFFFF;
    }
}

/* ---- recording ---- */

static void note_src(uintptr_t p, uint32_t n) {
    if (p < R.lo) R.lo = p;
    if (p + n > R.hi) R.hi = p + n;
}

static void rd(uint32_t g) {
    R.rd |= g & ~R.wr;
}

/* display-list level: the block stops depending on what comes next (R.dead: nothing of it is kept) */
static void kill(void) {
    R.dead = 1;
}

void obj_rec_addr(uint32_t w1, const void *p) {
    if (R.mtx_addr) {
        R.mtx_addr = 0;
        return;
    }
    if (w1 >= 0xF0000000u || (w1 >= 0x02000000u && w1 < 0x10000000u && !(w1 >= 0x02000000u && w1 < 0x03000000u)))
        R.seg_rd |= (uint16_t)(1u << (w1 >> 24 & 15));
}

static void rec_finish(RspState *st);

/* a call into a per-frame list: 1 when it is short and only sets registers */
int obj_rec_inc(RspState *st, uint32_t w0, uint32_t w1) {
    const uint32_t *l = st->resolve(w1, st->seg);
    if (!l || ((w0 >> 16) & 0xFF) != G_DL_PUSH || R.incs_n == OBJ_INCS) return 0;
    unsigned n = 0;
    for (;; n += 2) {
        uint32_t op = l[n] >> 24;
        if (R.inc_words_n + n + 2 > OBJ_INC_CMDS * 2) return 0;
        if (op == G_ENDDL) break;
        if (op != G_SETENVCOLOR && op != G_SETPRIMCOLOR && op != G_GEOMETRYMODE && op != G_SETOTHERMODE_H &&
            op != G_SETOTHERMODE_L && op != G_RDPPIPESYNC && op != G_RDPTILESYNC && op != G_RDPLOADSYNC &&
            op != G_SETCOMBINE && op != G_SETTILESIZE && op != G_TEXTURE)
            return 0;
    }
    n += 2;
    memcpy(&R.inc_words[R.inc_words_n], l, n * 4);
    R.incs[R.incs_n].w1 = w1, R.incs[R.incs_n++].n = n;
    R.inc_words_n += (int)n;
    R.mtx_addr = 1;
    return 1;
}

/* before a command that cannot be in a block: the block ends after its last triangle, the rest runs live */
void obj_rec_abort(void) {
    obj_stats[10]++;
    rec_finish(sSt);
}

void obj_rec_vtx(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t n = (w0 >> 12) & 0xFF, end = (w0 >> 1) & 0x7F;
    if (n > end || end > RSP_VTX_MAX) return;
    if (!OBJ_STATIC(w1) || R.vloads_n == OBJ_VLOADS) { /* vertices made by the game */
        obj_rec_abort();
        return;
    }
    const Vtx *src = st->resolve(w1, st->seg);
    if (!src) return;
    if (is_volatile((uintptr_t)src, (uintptr_t)(src + n))) {
        obj_rec_abort();
        return;
    }
    R.gm_rd |= (G_LIGHTING | G_TEXTURE_GEN) & ~R.gm_wr;
    int lit = (st->geometry_mode & G_LIGHTING) != 0;
    /* the opcode's byte holds the matrix and G_LIGHTING */
    R.vloads[R.vloads_n].w0 = (w0 & 0xFFFFFF) | (uint32_t)R.mtx_cur << 24 | (uint32_t)lit << 28, R.vloads[R.vloads_n++].src = src;
    note_src((uintptr_t)src, n * sizeof *src);
    for (uint32_t i = 0; i < n; i++) {
        RecVtx *v = &R.v[end - n + i];
        const Vtx_t *s = &src[i].v;
        v->x = s->ob[0], v->y = s->ob[1], v->z = s->ob[2];
        v->mtx = (uint8_t)R.mtx_cur, v->lit = (uint8_t)lit;
        for (int k = 0; k < 3; k++) v->n[k] = (int8_t)s->cn[k];
    }
    R.vtx |= (n >= 64 ? ~0ull : (1ull << n) - 1) << (end - n);
}

void obj_rec_gm(uint32_t w0, uint32_t w1) {
    R.gm_wr |= ~(w0 | 0xFF000000u) | w1;
    R.rd_dirty = 1;
}

void obj_rec_mtx(RspState *st, uint32_t w0, uint32_t w1) {
    uint32_t p = (w0 & 0xFF) ^ G_MTX_PUSH;
    if ((p & (G_MTX_PROJECTION | G_MTX_PUSH)) || !(p & G_MTX_LOAD) || R.mtx_n == OBJ_MTX) {
        obj_rec_abort();
        return;
    }
    const uint32_t *words = st->resolve(w1, st->seg);
    if (!words) return;
    R.mtx[R.mtx_n++].w1 = w1;
    R.mtx_cur = R.mtx_n;
    mtx_n64_read(words, R.mv[R.mtx_cur].m);
    R.mtx_addr = 1;
}

void obj_rec_rdp(RspState *st, uint32_t op, uint32_t w0, uint32_t w1) {
    uint32_t t = (w1 >> 24) & 7;
    R.rd_dirty = 1;
    switch (op) {
        case G_SETTILE: R.wr |= G(t); break;
        case G_SETTILESIZE: R.wr |= G(8 + t); break;
        case G_SETTIMG: R.wr |= G(OG_IMG); break;
        case G_LOADBLOCK:
        case G_LOADTILE:
            rd(G(t) | G(OG_IMG));
            R.wr |= G(st->rdp.tile[t].tmem ? OG_LOAD1 : OG_LOAD0);
            break;
        case G_LOADTLUT: {
            rd(G(t) | G(OG_IMG));
            const RdpTile *d = &st->rdp.tile[t];
            uint32_t dest = d->tmem >= 256 ? d->tmem - 256u : 0, count = ((w1 >> 14) & 1023) + 1;
            if (!st->rdp.img || rdp_tlut_is_volatile(st->rdp.img)) { /* a palette made each frame */
                obj_rec_abort();
                break;
            }
            if (R.tluts_n == OBJ_TLUTS) { /* a later load over an earlier one takes its place */
                int i = 0;
                while (i < OBJ_TLUTS && !(R.tluts[i].dest >= dest && R.tluts[i].dest + R.tluts[i].count <= dest + count)) i++;
                if (i == OBJ_TLUTS) {
                    kill();
                    break;
                }
                for (; i + 1 < OBJ_TLUTS; i++) R.tluts[i] = R.tluts[i + 1];
                R.tluts_n--;
                if (R.snap.tluts_n > R.tluts_n) kill(); /* the snapshot counts them */
            }
            ObjTlut *l = &R.tluts[R.tluts_n++];
            l->src = st->rdp.img, l->dest = (uint16_t)dest, l->count = (uint16_t)count;
            for (uint32_t i = dest >> 4; i < 16 && i * 16 < dest + count; i++) R.tluts_w |= 1u << i;
            break;
        }
        case G_MODIFYVTX: /* kept with the loads, for obj_lost */
            if (((w0 >> 16) & 0xFF) != G_MWO_POINT_ST || (w0 & 0xFFFF) >> 1 >= RSP_VTX_MAX) break;
            if (R.vloads_n == OBJ_VLOADS || !(R.vtx >> ((w0 & 0xFFFF) >> 1) & 1)) {
                obj_rec_abort();
                break;
            }
            R.vloads[R.vloads_n].w0 = VLOAD_ST | (w0 & 0xFFFF) >> 1, R.vloads[R.vloads_n++].src = (const void *)(uintptr_t)w1;
            break;
        case G_SETCOMBINE: R.wr |= G(OG_COMB); break;
        case G_SETPRIMCOLOR: R.wr |= G(OG_PRIM); break;
        case G_SETENVCOLOR: R.wr |= G(OG_ENV); break;
        case G_TEXTURE: R.wr |= G(OG_TEX); break;
        case G_RDPSETOTHERMODE: R.oh_wr |= 0xFFFFFFu, R.ol_wr = ~0u; break;
        case G_SETOTHERMODE_H:
        case G_SETOTHERMODE_L: {
            uint32_t len = (w0 & 0xFF) + 1, shift = 32 - ((w0 >> 8) & 0xFF) - len;
            uint32_t mask = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << shift;
            if (op == G_SETOTHERMODE_H) R.oh_wr |= mask;
            else R.ol_wr |= mask;
            break;
        }
        case G_SETFOGCOLOR:
        case G_SETFILLCOLOR:
        case G_SETCIMG:
        case G_SETZIMG: obj_rec_abort(); break;
        default: break;
    }
}

/* the combiner reads PRIM (or its alpha, PRIM_LOD_FRAC) / ENV somewhere: bits 0, 1 */
static int reads_prim_env(uint64_t cm, int two) {
    uint32_t h = (uint32_t)(cm >> 32), l = (uint32_t)cm;
    int r = 0;
    for (int n = 0; n <= two; n++) {
        int c[8] = {n ? h >> 5 & 15 : h >> 20 & 15, n ? l >> 24 & 15 : l >> 28 & 15, n ? l >> 6 & 7 : l >> 15 & 7,
                    n ? l >> 21 & 7 : h >> 12 & 7, n ? l >> 3 & 7 : l >> 12 & 7, n ? l & 7 : l >> 9 & 7,
                    n ? h & 31 : h >> 15 & 31, n ? l >> 18 & 7 : h >> 9 & 7};
        for (int i = 0; i < 8; i++) r |= c[i] == 3 ? 1 : c[i] == 5 ? 2 : 0;
        if (c[6] == G_CCMUX_PRIMITIVE_ALPHA || c[6] == G_CCMUX_PRIM_LOD_FRAC) r |= 1;
        if (c[6] == G_CCMUX_ENV_ALPHA) r |= 2;
        if (c[7] == G_ACMUX_PRIM_LOD_FRAC) r |= 1;
    }
    return r;
}

/* what the triangles drawn in this state read */
static void note_reads(RspState *st) {
    R.rd_dirty = 0;
    R.gm_rd |= (G_ZBUFFER | G_CULL_BOTH | G_FOG | G_LIGHTING | G_TEXTURE_GEN) & ~R.gm_wr;
    R.oh_rd |= (3u << G_MDSFT_CYCLETYPE) & ~R.oh_wr;
    R.ol_rd |= ~R.ol_wr;
    rd(G(OG_COMB) | G(OG_TEX));
    int two = (st->other_h & (3u << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
    int pe = reads_prim_env(st->combine, two);
    if (pe & 1) rd(G(OG_PRIM));
    if (pe & 2) rd(G(OG_ENV));
    int mask = st->tex_on ? cc_texel_mask(st->combine, two, st->prim_lod) : 0;
    for (int k = 0; k < 2; k++) {
        if (!(mask >> k & 1)) continue;
        unsigned t = (st->tex_tile + (unsigned)k) & 7;
        const RdpTile *d = &st->rdp.tile[t];
        rd(G(t) | G(8 + t) | G(d->tmem ? OG_LOAD1 : OG_LOAD0));
        if (d->fmt == G_IM_FMT_CI && !(R.tluts_w >> (d->siz == G_IM_SIZ_4b ? d->palette & 15 : 0) & 1)) rd(G(OG_TLUT));
    }
}

static void snapshot(RspState *st, const Gfx *end_pc, const Gfx **stack, int depth) {
    Snap *s = &R.snap;
    s->words_n = (uint32_t)(R.w - R.words);
    s->tris = st->cnt.tris;
    s->end_pc = end_pc, s->depth = depth;
    for (int i = R.d0; i < depth; i++) s->frames[i - R.d0] = stack[i];
    s->gm_wr = R.gm_wr, s->gm = st->geometry_mode;
    s->oh_wr = R.oh_wr, s->oh = st->other_h, s->ol_wr = R.ol_wr, s->ol = st->other_l;
    s->wr = R.wr;
    s->vtx_mask = R.vtx;
    s->vloads_n = R.vloads_n, s->tluts_n = R.tluts_n, s->mtx_ops = R.mtx_n;
    TEXW(st, s->tex), s->lod = st->prim_lod;
    memcpy(s->regs, (const uint8_t *)st + REGS0, sizeof s->regs);
}

static int loaded(uint32_t i) {
    i >>= 1;
    return i < 64 && (R.vtx >> i & 1);
}

/* before a triangle command is drawn; the one before it is complete: the block may end there. at: this command */
void obj_rec_tri(RspState *st, uint32_t w0, uint32_t w1, const Gfx *at, const Gfx **stack, int depth) {
    uint32_t l = st->other_l;
    (void)at, (void)stack, (void)depth;
    if (R.dead || (st->geometry_mode & G_TEXTURE_GEN) || (l & ZMODE_DEC) == ZMODE_DEC ||
        !(st->geometry_mode & G_ZBUFFER) || !(l & Z_CMP)) {
        rec_finish(st);
        return;
    }
    int ok = loaded(w0 >> 16 & 0xFF) && loaded(w0 >> 8 & 0xFF) && loaded(w0 & 0xFF);
    if (w1 >> 31) ok = ok && loaded(w1 >> 16 & 0x7F) && loaded(w1 >> 8 & 0xFF) && loaded(w1 & 0xFF);
    if (!ok) { /* a vertex loaded before the block */
        obj_rec_abort();
        return;
    }
    if (R.rd_dirty) note_reads(st);
}

/* after it was drawn: pc is the command that follows */
void obj_rec_tri_done(RspState *st, const Gfx *pc, const Gfx **stack, int depth) {
    if (R.dead || st->tex_missing || st->tcache->degraded != R.degraded) {
        kill();
        rec_finish(st);
        return;
    }
    snapshot(st, pc, stack, depth);
}

/* the combiner as out = k * shade + b per channel; 0: not of that form (or a bright scene would clamp wrong) */
static int affine(CcProg *p, uint32_t alpha, uint8_t k[3], uint8_t b[3]) {
    uint32_t a = alpha << 24, c0 = cc_run_word(p, a), c1 = cc_run_word(p, a | 0xFFFFFF), ch = cc_run_word(p, a | 0x808080);
    uint32_t a2 = (alpha ^ 0x80) << 24;
    if ((cc_run_word(p, a2 | 0xFFFFFF) ^ c1) & 0xFFFFFF) return 0; /* SHADE_ALPHA in the color */
    for (int c = 0; c < 3; c++) {
        int x = c0 >> (8 * c) & 255, y = c1 >> (8 * c) & 255, h = ch >> (8 * c) & 255, e = h - (x + (y - x) * 128 / 255);
        if (y < x || e > 3 || e < -3) return 0;
        uint32_t o = cc_run_word(p, a | 255u << (8 * c));
        for (int d = 0; d < 3; d++)
            if (d != c && ((o ^ c0) >> (8 * d) & 255)) return 0;
        k[c] = (uint8_t)(y - x), b[c] = (uint8_t)x;
    }
    return 1;
}

/* the current combiner for lit vertices: a GE material or a program for the CPU */
static void use_prog(RspState *st, uint32_t alpha) {
    if (R.prog_stamp == st->prog_stamp) return;
    R.prog_stamp = st->prog_stamp;
    static CcProg p;
    p = st->prog;
    memset(p.reg, 0, p.first ? 4 : 8); /* scratch of the last run */
    uint8_t k[3], b[3];
    static CcProg q;
    q = p;
    if (!R.cpu_lit && affine(&q, alpha, k, b)) {
        int i = 0;
        for (; i < R.mats_n; i++)
            if (!memcmp(R.mats[i].k, k, 3) && !memcmp(R.mats[i].b, b, 3)) break;
        if (i == R.mats_n) {
            if (i == OBJ_MATS) {
                kill();
                return;
            }
            memcpy(R.mats[i].k, k, 3), memcpy(R.mats[i].b, b, 3), R.mats[i].emi = 0;
            R.mats_n++;
        }
        R.prog_kind = 1, R.prog_mat = i;
        return;
    }
    R.prog_kind = 0;
    if (R.progs_n && !memcmp(&R.progs[R.progs_n - 1], &p, sizeof p)) {
        R.prog_ix = R.progs_n - 1;
        return;
    }
    if (R.progs_n == OBJ_PROGS) {
        kill();
        return;
    }
    R.progs[R.progs_n] = p, R.prog_ix = R.progs_n++;
}

/* an SPE_EMI for each use of a material needs its own patch: a second use gets a second entry */
static void material(int i) {
    if (R.cur_mat == i) return;
    if (R.mats[i].emi) {
        if (R.mats_n == OBJ_MATS) {
            kill();
            return;
        }
        R.mats[R.mats_n] = R.mats[i], R.mats[R.mats_n].emi = 0;
        i = R.mats_n++;
        R.prog_mat = i;
    }
    const ObjMat *m = &R.mats[i];
    cmd1(GX_DIF_AMB, c5(m->k[0]) | c5(m->k[1]) << 5 | c5(m->k[2]) << 10);
    uint32_t *q = cmd(GX_SPE_EMI, 1);
    if (!q) return;
    *q = 0;
    R.mats[i].emi = (uint16_t)(q - R.words);
    R.cur_mat = i, R.last_col_kind = 0;
}

/* ---- triangles of one state joined ----
 * The GE's polygon and vertex memory (2048, 6144) hold less than some views need, and separate triangles share
 * nothing. The triangles recorded under one state are gathered; two that make a flat convex quad with colors and
 * texture coordinates linear over it become one, the others strips. Done once, at recording. Translucent
 * triangles keep their order (only neighbours in it are joined). NDS_EXTRA=-DOBJ_NO_JOIN: separate triangles. */
#define JOIN_MAX 64
#define JOIN_WORDS 2048 /* more than JOIN_MAX triangles can take */
#ifdef __arm__
#define BIG_BSS __attribute__((section(".twl_bss"))) /* the DS part of main RAM is nearly full */
#else
#define BIG_BSS
#endif
typedef struct {
    int16_t x, y, z, s, t;
    uint8_t mtx, kind; /* kind: c is 0 a color, 1 a normal for the GE's lights, 2 + n a normal and alpha for program n */
    uint32_t c;
} JoinVtx;
static JoinVtx sJv[JOIN_MAX * 3] BIG_BSS;
static uint8_t sJt[JOIN_MAX][3] BIG_BSS;        /* its corners */
static uint8_t sJvNext[JOIN_MAX * 3] BIG_BSS, sJeNext[JOIN_MAX * 3] BIG_BSS;
static uint8_t sJvHead[128] BIG_BSS, sJeHead[128] BIG_BSS;
static uint8_t sJused[JOIN_MAX] BIG_BSS;
static int sJn, sJvN, sJclit; /* triangles, different corners, corners lit by the CPU */
unsigned obj_join_stats[4]; /* triangles, quads, strips, triangles in strips */

static int translucent(void) {
    return R.poly_equal || R.alpha < 31 || R.tex_fmt == GE_TEX_A3I5 || R.tex_fmt == GE_TEX_A5I3;
}

static int join_vtx(const JoinVtx *v) {
    typedef uint32_t __attribute__((may_alias)) W;
    const W *a = (const W *)(const void *)v;
    unsigned h = (a[0] * 2654435761u ^ a[1] * 40503u ^ a[2] * 2246822519u ^ a[3]) * 2654435761u >> 25;
    for (int i = sJvHead[h]; i != 0xFF; i = sJvNext[i]) {
        const W *b = (const W *)(const void *)&sJv[i];
        if (a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3]) return i;
    }
    sJv[sJvN] = *v, sJvNext[sJvN] = sJvHead[h], sJvHead[h] = (uint8_t)sJvN;
    return sJvN++;
}

static void put_vtx(int ix) {
    const JoinVtx *v = &sJv[ix];
    if (v->mtx != R.cur_mtx) {
        cmd1(GX_MTX_RESTORE, v->mtx + 1u);
        R.cur_mtx = v->mtx, R.last_col_kind = 0;
    }
    if (v->kind >= 2) {
        uint32_t *q = cmd(GX_COLOR, 1);
        if (!q) return;
        *q = 0;
        ObjLit *l = &R.clit[R.clit_n++]; /* there is room: rec_triangle */
        l->off = (uint16_t)(q - R.words), l->prog = (uint8_t)(v->kind - 2), l->mtx = v->mtx, l->src = v->c;
        R.last_col_kind = 0;
    } else if (R.last_col_kind != v->kind + 1 || R.last_col != v->c) {
        cmd1(v->kind ? GX_NORMAL : GX_COLOR, v->c), R.last_col_kind = v->kind + 1, R.last_col = v->c;
    }
    uint32_t tc = (uint16_t)v->s | (uint32_t)(uint16_t)v->t << 16;
    if (!R.pos_ok || tc != R.last_tc) cmd1(GX_TEXCOORD, tc), R.last_tc = tc;
    int dx = v->x - R.px, dy = v->y - R.py, dz = v->z - R.pz;
    if (R.pos_ok && dx >= -512 && dx < 512 && dy >= -512 && dy < 512 && dz >= -512 && dz < 512) {
        cmd1(GX_VTX_DIFF, ((uint32_t)dx & 0x3FF) | ((uint32_t)dy & 0x3FF) << 10 | ((uint32_t)dz & 0x3FF) << 20);
    } else {
        uint32_t *q = cmd(GX_VTX_16, 2);
        if (!q) return;
        q[0] = (uint16_t)v->x | (uint32_t)(uint16_t)v->y << 16, q[1] = (uint16_t)v->z;
    }
    R.px = v->x, R.py = v->y, R.pz = v->z, R.pos_ok = 1;
}

/* the edge a -> b of a triangle not used yet: id 3 * triangle + corner of a; -1 none */
static int edge_find(int a, int b) {
    for (int e = sJeHead[(a * 7 + b) & 127]; e != 0xFF; e = sJeNext[e]) {
        const uint8_t *t = sJt[e / 3];
        if (!sJused[e / 3] && t[e % 3] == a && t[(e + 1) % 3] == b) return e;
    }
    return -1;
}

/* triangles (a, b, o) and (b, a, d): one quad o, a, d, b? With D = e1 x e2 seen along the plane's main axis, d is
 * at (U, W) / D in the base e1 = b - a, e2 = o - a: convex when U > 0, W < 0, U + W < D; flat and linear when each
 * coordinate and attribute at d is what this base gives (one unit, half a texel, one color step of rounding) */
static int quad_ok(const JoinVtx *a, const JoinVtx *b, const JoinVtx *o, const JoinVtx *d) {
    if (a->mtx != b->mtx || a->mtx != o->mtx || a->mtx != d->mtx) return 0;
    if (a->kind != b->kind || a->kind != o->kind || a->kind != d->kind) return 0;
    const int e1[3] = {b->x - a->x, b->y - a->y, b->z - a->z}, e2[3] = {o->x - a->x, o->y - a->y, o->z - a->z};
    const int e3[3] = {d->x - a->x, d->y - a->y, d->z - a->z};
    int64_t best = 0, D = 0;
    int k = 0;
#define DET(p, q, i, j) ((int64_t)(p)[i] * (q)[j] - (int64_t)(p)[j] * (q)[i])
    for (int m = 0; m < 3; m++) {
        int64_t n = DET(e1, e2, (m + 1) % 3, (m + 2) % 3), l = n < 0 ? -n : n;
        if (l > best) best = l, D = n, k = m;
    }
    if (!best) return 0;
    int i = (k + 1) % 3, j = (k + 2) % 3;
    int64_t U = DET(e3, e2, i, j), W = DET(e1, e3, i, j);
#undef DET
    if (D < 0) D = -D, U = -U, W = -W;
    if (U <= 0 || W >= 0 || U + W >= D) return 0;
#define LINEAR(fa, fb, fo, fd, tol) \
    do { \
        int64_t r = D * ((fd) - (fa)) - U * ((fb) - (fa)) - W * ((fo) - (fa)); \
        if (r > D * (tol) || r < -D * (tol)) return 0; \
    } while (0)
    LINEAR(0, e1[k], e2[k], e3[k], 1);
    LINEAR(a->s, b->s, o->s, d->s, 8);
    LINEAR(a->t, b->t, o->t, d->t, 8);
    if (a->c == b->c && a->c == o->c && a->c == d->c) return 1;
    if (a->kind >= 2 && ((a->c ^ b->c) | (a->c ^ o->c) | (a->c ^ d->c)) >> 24) return 0; /* alpha */
    int bits = a->kind == 0 ? 5 : a->kind == 1 ? 10 : 8, tol = a->kind == 0 ? 1 : a->kind == 1 ? 8 : 2;
    for (int f = 0; f < 3; f++) {
        int sh = 32 - bits * (f + 1), dn = 32 - bits;
#define F(v) (a->kind ? (int32_t)((v)->c << sh) >> dn : (int32_t)((v)->c << sh >> dn))
        LINEAR(F(a), F(b), F(o), F(d), tol);
#undef F
    }
#undef LINEAR
    return 1;
}

/* ---- fewer vertices for small far objects ----
 * A character a few dozen pixels high still has hundreds of triangles, most of them under a pixel: a few of them
 * fill the GE. When its memory runs short (st->lod_px, gfx_nds.c load_level) vertices of one matrix in the same
 * cell take the place of the first one there; triangles with two corners in one cell go. Corners move together:
 * no gaps. */
#define LOD_SLOTS 512
static struct {
    int16_t c[3], p[3];
    uint8_t mtx, used;
} sLod[LOD_SLOTS] BIG_BSS;
static int sLodN;

static void lod_merge(JoinVtx *v) {
    int sh = R.lod, a = v->x >> sh, b = v->y >> sh, c = v->z >> sh;
    unsigned h = ((unsigned)a * 2654435761u ^ (unsigned)b * 2246822519u ^ (unsigned)c * 3266489917u ^ v->mtx * 40503u) *
                 2654435761u >> 23;
    for (;; h = (h + 1) & (LOD_SLOTS - 1)) {
        if (!sLod[h].used) {
            if (sLodN >= LOD_SLOTS * 3 / 4) return;
            sLodN++;
            sLod[h].used = 1, sLod[h].mtx = v->mtx, sLod[h].c[0] = (int16_t)a, sLod[h].c[1] = (int16_t)b;
            sLod[h].c[2] = (int16_t)c, sLod[h].p[0] = v->x, sLod[h].p[1] = v->y, sLod[h].p[2] = v->z;
            return;
        }
        if (sLod[h].mtx == v->mtx && sLod[h].c[0] == a && sLod[h].c[1] == b && sLod[h].c[2] == c) {
            v->x = sLod[h].p[0], v->y = sLod[h].p[1], v->z = sLod[h].p[2];
            return;
        }
    }
}

static int same_place(const JoinVtx *a, const JoinVtx *b) {
    return a->x == b->x && a->y == b->y && a->z == b->z && a->mtx == b->mtx;
}

static float norm3(int32_t a, int32_t b, int32_t c) {
    float x = (float)a * (1 / 65536.f), y = (float)b * (1 / 65536.f), z = (float)c * (1 / 65536.f); /* s15.16 */
    return sqrtf(x * x + y * y + z * z);
}

/* the units st->lod_px pixels cover at the object's nearest point */
static float lod_cell(const RspState *st, const ObjPc *e) {
    static int32_t kp[4];
    static float kx, kw;
    const int32_t *p = st->proj, *m = st->model[st->model_top];
    static Mtx32 own;
    if (e->lod_w1) {
        const uint32_t *w = st->resolve(e->lod_w1, st->seg);
        if (!w) return 0;
        mtx_n64_read(w, own.m);
        m = own.m;
    }
    if (p[0] != kp[0] || p[4] != kp[1] || p[8] != kp[2] || p[3] != kp[3]) {
        kp[0] = p[0], kp[1] = p[4], kp[2] = p[8], kp[3] = p[3];
        kx = norm3(p[0], p[4], p[8]), kw = norm3(p[3], p[7], p[11]);
    }
    float s = norm3(m[0], m[1], m[2]);
    int64_t o = ((int64_t)m[12] * p[3] + (int64_t)m[13] * p[7] + (int64_t)m[14] * p[11]) >> 16;
    float w = (float)(int32_t)(o + p[15]) * (1 / 65536.f) - 2.f * e->lod_r * s * kw;
    if (w <= 0 || s <= 0) return 0;
    return w * st->lod_px / (s * kx * 128.f);
}

/* does a block of this lod do for cells of up to f units? (some slack: a distance that wavers does not record again) */
static int lod_fits(int lod, float f) {
    float c = (float)(1 << lod);
    return lod ? c <= 1.25f * f && c > 0.3f * f : f < 2;
}

static int sJmode; /* the primitive type begun, -1 none */
static void put_begin(int mode) {
    if (mode == 2 || mode != sJmode) cmd1(GX_BEGIN, (uint32_t)mode);
    sJmode = mode;
}

/* the quad of triangle i and one it shares an edge with (only j when j >= 0) */
static int join_quad(int i, int j) {
    const uint8_t *t = sJt[i];
    for (int r = 0; r < 3; r++) {
        int a = t[r], b = t[(r + 1) % 3], o = t[(r + 2) % 3], e = edge_find(b, a);
        if (e < 0 || e / 3 == i || (j >= 0 && e / 3 != j)) continue;
        int d = sJt[e / 3][(e + 2) % 3];
        if (!quad_ok(&sJv[a], &sJv[b], &sJv[o], &sJv[d])) continue;
        sJused[i] = sJused[e / 3] = 1;
        put_begin(1);
        put_vtx(o), put_vtx(a), put_vtx(d), put_vtx(b);
        obj_join_stats[1]++;
        return 1;
    }
    return 0;
}

/* the longest strip from triangle i (in order: only through i + 1, i + 2...), in seq; returns its corners */
static int join_strip(int i, int r, int order, uint8_t *seq, uint8_t *tri) {
    const uint8_t *t = sJt[i];
    int n = 3, last = i;
    seq[0] = t[r], seq[1] = t[(r + 1) % 3], seq[2] = t[(r + 2) % 3], tri[0] = (uint8_t)i;
    sJused[i] = 1;
    for (;;) {
        int x = seq[n - 2], y = seq[n - 1], e = n & 1 ? edge_find(y, x) : edge_find(x, y); /* the winding turns */
        if (e < 0 || (order && e / 3 != last + 1)) break;
        last = e / 3, sJused[last] = 1;
        tri[n - 2] = (uint8_t)last;
        seq[n++] = sJt[last][(e + 2) % 3];
    }
    for (int k = 0; k < n - 2; k++) sJused[tri[k]] = 0;
    return n;
}

/* the gathered triangles go to the block */
static void join_flush(void) {
    int n = sJn;
    if (!n) return;
    sJn = sJvN = sJclit = 0, sJmode = -1;
    obj_join_stats[0] += (unsigned)n;
    memset(sJvHead, 0xFF, sizeof sJvHead);
#ifndef OBJ_NO_JOIN
    int order = translucent();
    memset(sJeHead, 0xFF, sizeof sJeHead);
    memset(sJused, 0, (unsigned)n);
    for (int e = n * 3 - 1; e >= 0; e--) { /* first triangles first in the lists */
        const uint8_t *t = sJt[e / 3];
        unsigned h = (unsigned)(t[e % 3] * 7 + t[(e + 1) % 3]) & 127;
        sJeNext[e] = sJeHead[h], sJeHead[h] = (uint8_t)e;
    }
    if (!order)
        for (int i = 0; i < n; i++)
            if (!sJused[i]) join_quad(i, -1);
    static uint8_t seq[2][JOIN_MAX + 2], tri[2][JOIN_MAX];
    for (int i = 0; i < n; i++) {
        if (sJused[i]) continue;
        if (order && i + 1 < n && join_quad(i, i + 1)) continue;
        int best = 0, c = 0;
        for (int r = 0; r < 3; r++) {
            int m = join_strip(i, r, order, seq[!c], tri[!c]);
            if (m > best) best = m, c = !c;
        }
        for (int k = 0; k < best - 2; k++) sJused[tri[c][k]] = 1;
        if (best > 3) obj_join_stats[2]++, obj_join_stats[3] += (unsigned)best - 2;
        put_begin(best > 3 ? 2 : 0);
        for (int k = 0; k < best; k++) put_vtx(seq[c][k]);
    }
#else
    put_begin(0);
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 3; k++) put_vtx(sJt[i][k]);
#endif
}

static void rec_triangle(void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    (void)ctx;
    RspState *st = sSt;
    const GeVtx *v[3] = {a, b, c};
    if (R.dead) return;
    if (sJn == JOIN_MAX) join_flush();
    /* the triangles gathered always have room: when it ends, the block does */
    if (R.w_end - R.w < JOIN_WORDS || R.clit_n + sJclit + 3 > OBJ_CLIT ||
        (sJclit && R.w - R.words > 0xFFFF - JOIN_WORDS)) {
        kill();
        return;
    }
    /* a new state was announced by the setters below, which flushed: sJn is 0 */
    if (R.tex_new) {
        cmd1(GX_TEXIMAGE, R.texparam);
        if (R.texparam) cmd1(GX_PLTT, R.pltt);
    }
    if (R.attr_new) {
        uint32_t cull = R.cull == GE_CULL_BACK ? 2u : R.cull == GE_CULL_FRONT ? 1u : 3u;
        uint32_t at = 0xF | cull << 6 | 1u << 12 | 1u << 13 | (uint32_t)(R.poly_equal != 0) << 14 |
                      (uint32_t)(R.poly_fog != 0) << 15 | (uint32_t)R.alpha << 16 | (R.poly_equal ? 63u << 24 : 0);
        uint32_t *q = cmd(GX_POLYGON_ATTR, 1);
        if (!q) return;
        *q = at;
        /* only translucent pixels compare polygon IDs */
        if (!R.poly_equal && translucent()) {
            if (R.ids_n == OBJ_IDS) kill();
            else R.ids[R.ids_n++] = (uint16_t)(q - R.words);
        }
    }
    R.attr_new = R.tex_new = 0;
    const uint8_t *base = (const uint8_t *)&st->vtx[0].shaded;
    JoinVtx o[3];
    for (int k = 0; k < 3; k++) {
        uintptr_t d = (uintptr_t)v[k] - (uintptr_t)base;
        int i = d < sizeof st->vtx && d % sizeof(RspVtx) == 0 ? (int)(d / sizeof(RspVtx)) : R.prev[k];
        R.prev[k] = i;
        const RecVtx *rv = &R.v[i];
#ifdef FADE_BANDS
        RecVtx cut;
        if (v[k] >= rsp_fade_v && v[k] < rsp_fade_v + 5) { /* a vertex made by rsp_fade_tri, its color final */
            cut = R.v[rsp_fade_src[0]];
            for (int j = 0; j < 3; j++) { /* one matrix, positions as loaded (not rebased) */
                const RecVtx *q = &R.v[rsp_fade_src[j]];
                const GeVtx *g = &st->vtx[rsp_fade_src[j]].shaded;
                if (q->lit || q->mtx != cut.mtx || q->x != g->x || q->y != g->y || q->z != g->z) {
                    kill();
                    return;
                }
            }
            cut.x = v[k]->x, cut.y = v[k]->y, cut.z = v[k]->z;
            rv = &cut;
        }
#endif
        JoinVtx *w = &o[k];
        w->x = rv->x, w->y = rv->y, w->z = rv->z, w->s = v[k]->s, w->t = v[k]->t, w->mtx = rv->mtx;
        if (rv->lit) {
            uint32_t al = st->vtx[i].v.a;
            if (R.prog_stamp != st->prog_stamp) {
                join_flush(); /* one material per batch: it goes out before its triangles */
                use_prog(st, al);
                if (R.dead) return;
            }
            if (R.prog_kind) {
                if (R.cur_mat != R.prog_mat) join_flush();
                R.lit = 1;
                material(R.prog_mat);
                if (R.dead) return;
                w->kind = 1, w->c = 0;
                for (int j = 0; j < 3; j++) w->c |= ((uint32_t)(rv->n[j] * 4) & 0x3FF) << (10 * j);
            } else {
                w->kind = (uint8_t)(2 + R.prog_ix);
                w->c = (uint32_t)(uint8_t)rv->n[0] | (uint32_t)(uint8_t)rv->n[1] << 8 |
                       (uint32_t)(uint8_t)rv->n[2] << 16 | al << 24;
            }
        } else {
            w->kind = 0;
            w->c = rgb15((uint32_t)v[k]->r | (uint32_t)v[k]->g << 8 | (uint32_t)v[k]->b << 16);
        }
    }
    if (!R.lod_mtx) R.lod_mtx = o[0].mtx + 1;
    for (int k = 0; k < 3; k++) {
        uint32_t x = (uint32_t)abs(o[k].x), y = (uint32_t)abs(o[k].y), z = (uint32_t)abs(o[k].z);
        if (x > R.lod_r) R.lod_r = x;
        if (y > R.lod_r) R.lod_r = y;
        if (z > R.lod_r) R.lod_r = z;
    }
    if (R.lod) {
        for (int k = 0; k < 3; k++) lod_merge(&o[k]);
        if (same_place(&o[0], &o[1]) || same_place(&o[1], &o[2]) || same_place(&o[2], &o[0])) return;
    }
    for (int k = 0; k < 3; k++) sJt[sJn][k] = (uint8_t)join_vtx(&o[k]), sJclit += o[k].kind >= 2;
    sJn++;
}

static void rec_modelview(void *ctx, const int32_t m[16]) {
    (void)ctx, (void)m;
}
static void rec_set_poly(void *ctx, int cull, int alpha) {
    (void)ctx;
    if (!R.attr_new && cull == R.cull && alpha == R.alpha && !translucent()) return;
    join_flush();
    R.cull = cull, R.alpha = alpha, R.attr_new = 1;
}
static void rec_poly_equal(void *ctx, int on) {
    (void)ctx;
    if (on == R.poly_equal) return;
    join_flush();
    R.poly_equal = on, R.attr_new = 1;
}
static void rec_poly_fog(void *ctx, int on) {
    (void)ctx;
    if (on == R.poly_fog) return;
    join_flush();
    R.poly_fog = on, R.attr_new = 1;
}
static void rec_bind(void *ctx, const GeTex *t) {
    (void)ctx;
    uint32_t f = 0, pltt = R.pltt;
    if (t) {
        /* as ge_nds.c bind_texture */
        f = (t->vram_off >> 3) | (uint32_t)t->log_w << 20 | (uint32_t)t->log_h << 23 | (uint32_t)t->format << 26 | 1u << 30;
        if (t->repeat_s || t->mirror_s) f |= 1u << 16;
        if (t->repeat_t || t->mirror_t) f |= 1u << 17;
        if (t->mirror_s) f |= 1u << 18;
        if (t->mirror_t) f |= 1u << 19;
        if (t->color0_transparent) f |= 1u << 29;
        pltt = t->pal_off >> 4;
    }
    uint32_t fmt = t ? t->format : 0;
    if (!R.tex_new && f == R.texparam && pltt == R.pltt) return;
    join_flush();
    if (fmt != R.tex_fmt) R.attr_new = 1; /* the polygon ID follows translucency */
    R.tex_fmt = fmt, R.texparam = f, R.pltt = pltt, R.tex_new = 1;
}

/* the display list from pc on is recorded */
static void rec_begin(RspState *st, ObjPc *e, const Gfx *pc, int depth, int lod) {
    if ((uint32_t)(sEnd - sHead) < OBJ_MIN_FREE) {
        drop_all();
        e = pc_find(pc);
    }
    if (st->be != sReal) ge_nds_dma_wait(), st->be = sReal;
    memset(&R, 0, offsetof(__typeof__(R), v));
    R.mtx_n = R.mtx_cur = R.mats_n = R.ids_n = R.progs_n = R.clit_n = R.vloads_n = R.tluts_n = 0;
    sJn = sJvN = sJclit = 0;
    memset(sJvHead, 0xFF, sizeof sJvHead);
    R.lit = 0, R.snap.words_n = 0, R.snap.tluts_n = 0, R.snap.end_pc = 0;
    R.prog_stamp = st->shade_stamp - 1, R.prog_kind = 0;
    R.e = e, R.pc = pc, R.d0 = depth;
    R.lod = (uint8_t)lod, R.lod_mtx = 0, R.lod_r = 0;
    if (lod) memset(sLod, 0, sizeof sLod), sLodN = 0;
    R.words = R.w = (uint32_t *)(void *)(((uintptr_t)sHead + sizeof(ObjBlock) + 31) & ~(uintptr_t)31);
    R.w_end = (uint32_t *)(void *)(sEnd - 32u * 1024u);
    R.hdr_n = 4;
    R.cur_mtx = R.cur_mat = -1, R.attr_new = R.tex_new = 1;
    R.rd_dirty = 1;
    R.cpu_lit = st->lights.count > OBJ_LIGHTS;
#ifdef OBJ_NO_GE_LIGHT
    R.cpu_lit = 1;
#endif
    R.g_gm = st->geometry_mode, R.g_oh = st->other_h, R.g_ol = st->other_l;
    for (int i = 0; i < 16; i++) R.seg0[i] = (uint32_t)st->seg[i];
    TEXW(st, R.tex0), R.lod0 = st->prim_lod;
    memcpy(R.regs0, (const uint8_t *)st + REGS0, sizeof R.regs0);
    memcpy(R.mv[0].m, st->model[st->model_top], sizeof R.mv[0].m);
    R.lo = (uintptr_t)pc, R.hi = R.lo + 8;
    R.degraded = st->tcache->degraded;
    R.dep_was = st->load_dep, st->load_dep = 0;
    R.fog_was = st->fog_sent, st->fog_sent = 0;
    st->tcache->log = R.tex, st->tcache->log_n = 0, st->tcache->log_max = OBJ_TEX;
    /* everything the block needs is sent again */
    st->poly_sent = -1, st->tex_dirty = 1, st->tex_bound_valid = 0, st->model_dirty = 1, st->tri_fast = 0;
    R.tris0 = R.snap.tris = st->cnt.tris, R.snap.depth = depth;
    st->geo_d0 = (int8_t)depth;
    st->geo_rec = 2;
    st->be = &sObjBe;
    e->recs++;
    sRecCount++;
}



static uint16_t *put_spans(uint16_t *o, uint32_t groups, const uint8_t *regs, uint8_t *n) {
    *n = 0;
    for (int g = 0; g < OG_N; g++) {
        if (!(groups >> g & 1) || g == OG_TEX) continue;
        Span s = group_span(g);
        *o++ = s.off, *o++ = s.n;
        memcpy(o, regs + s.off - REGS0, s.n * 2u);
        o += s.n;
        (*n)++;
    }
    return o;
}

/* the recording ends: its triangles are sent; kept when nothing was wrong */
static void rec_finish(RspState *st) {
    join_flush(); /* also when dead: they were drawn before the trouble */
    uint32_t n = R.snap.end_pc ? (uint32_t)(R.w - R.words) : 0;
    int fog = st->fog_sent, triangles = R.snap.end_pc != 0;
    uint8_t dep = st->load_dep;
    st->load_dep |= R.dep_was;
    st->geo_rec = 0;
    st->tcache->log = 0;
    st->be = sReal;
    if (R.dead) n = (uint32_t)(R.w - R.words); /* what was drawn before the trouble */
    if (R.w > R.w_end) n = 0;
    if (R.fog_was) st->fog_sent = 1;
    if (n) {
        /* the last header's unused commands are NOPs; commands past the snapshot have no triangle: cut there
         * only when the header is complete */
        n = (uint32_t)(R.w - R.words);
        const Mtx32 *mv[OBJ_MTX + 1];
        for (int i = 0; i <= R.mtx_n; i++) mv[i] = &R.mv[i];
        ge_nds_dma_wait();
        if (R.lit) {
            send_lights(&st->lights);
            for (int i = 0; i < R.mats_n; i++)
                if (R.mats[i].emi) R.words[R.mats[i].emi] = emission(&R.mats[i], st->lights.slot[st->lights.count].col);
        }
        if (R.clit_n) light_clit(st, R.words, R.clit, R.clit_n, R.progs, mv, R.mtx_n);
        unsigned id = ge_nds_poly_world_take((unsigned)R.ids_n);
        for (int i = 0; i < R.ids_n; i++) {
            id = id + 1 < GE_POLY_ID_WORLD ? id + 1 : 0;
            R.words[R.ids[i]] = (R.words[R.ids[i]] & ~(63u << 24)) | id << 24;
        }
        for (int i = 0; i <= R.mtx_n; i++) send_mtx(R.mv[i].m, i + 1, R.lit);
        GX(GX_MTX_MODE) = 2;
        ge_nds_dc_flush(R.words, n * 4);
        ge_nds_dma_send(R.words, n);
        geo_guard(st);
    }
    /* the live path sends its state again */
    st->poly_sent = -1, st->tex_dirty = 1, st->tex_bound_valid = 0, st->model_dirty = 1, st->tri_fast = 0;

    uint32_t frame = frame_now();
    ObjPc *e = R.e;
    if (R.dead || !triangles || !e || st->tcache->log_n >= OBJ_TEX) {
        ge_nds_dma_wait(); /* the arena space is given back */
        if (e) e->skip_until = frame + (R.dead ? 30 : 300);
        obj_stats[3]++;
        return;
    }
    ObjBlock *b = (ObjBlock *)(void *)sHead;
    memset(b, 0, sizeof *b);
    b->words = R.words, b->words_n = n, b->tris = R.snap.tris - R.tris0;
    b->end_pc = R.snap.end_pc;
    b->frames_n = (uint8_t)(R.snap.depth - R.d0);
    for (int i = 0; i < b->frames_n; i++) b->frames[i] = R.snap.frames[i];
    b->lod = R.lod;
    if (!e->lod_r) {
        e->lod_w1 = R.lod_mtx > 1 ? R.mtx[R.lod_mtx - 2].w1 : 0;
        e->lod_r = (uint16_t)(R.lod_r ? R.lod_r : 1);
    }
    b->load_dep = dep, b->fade_step = st->fade_step, b->one_pass = st->one_pass;
    b->gm_rd = R.gm_rd, b->gm_val = R.g_gm & R.gm_rd;
    b->oh_rd = R.oh_rd, b->oh_val = R.g_oh & R.oh_rd;
    b->ol_rd = R.ol_rd, b->ol_val = R.g_ol & R.ol_rd;
    b->gm_wr = R.snap.gm_wr, b->gm_post = R.snap.gm & b->gm_wr;
    b->oh_wr = R.snap.oh_wr, b->oh_post = R.snap.oh & b->oh_wr;
    b->ol_wr = R.snap.ol_wr, b->ol_post = R.snap.ol & b->ol_wr;
    b->wr = R.snap.wr;
    memcpy(b->key_tex, R.tex0, sizeof b->key_tex), memcpy(b->tex_post, R.snap.tex, sizeof b->tex_post);
    b->tex_rd = R.rd >> OG_TEX & 1;
    b->prim_lod_rd = R.rd >> OG_PRIM & 1, b->prim_lod = R.lod0, b->prim_lod_post = R.snap.lod;
    b->lights_max = R.lit ? OBJ_LIGHTS : RSP_LIGHTS_MAX;
    b->fog = (uint8_t)fog, b->lit = R.lit;
    b->mtx_n = (uint8_t)R.mtx_n, b->mtx_ops = (uint8_t)R.snap.mtx_ops;
    memcpy(b->mtx, R.mtx, sizeof b->mtx);
    b->mats_n = (uint8_t)R.mats_n;
    memcpy(b->mats, R.mats, sizeof b->mats);
    memcpy(b->amb, st->lights.slot[st->lights.count].col, 3), b->amb_ok = 1;
    b->tluts_n = (uint8_t)R.snap.tluts_n;
    memcpy(b->tluts, R.tluts, sizeof b->tluts);
    b->tex_n = (uint8_t)st->tcache->log_n;
    for (int i = 0; i < b->tex_n; i++) b->tex[i] = R.tex[i], b->tex_gen[i] = R.tex[i]->gen;
    b->vtx_mask = R.snap.vtx_mask;
    note_src((uintptr_t)b->end_pc - 8, 8);
    b->lo = R.lo, b->hi = R.hi;
    if (b->lo < sLo) sLo = b->lo;
    if (b->hi > sHi) sHi = b->hi;
    /* lists after the words (32 KB kept free for them) */
    uint8_t *p = (uint8_t *)(R.words + n);
#define PUT(field, src, count) \
    do { \
        b->field = (void *)p; \
        memcpy(p, src, (count) * sizeof *(src)); \
        p += ((count) * sizeof *(src) + 3) & ~3u; \
    } while (0)
    PUT(ids, R.ids, (unsigned)R.ids_n);
    b->ids_n = (uint8_t)R.ids_n;
    PUT(clit, R.clit, (unsigned)R.clit_n);
    b->clit_n = (uint16_t)R.clit_n;
    PUT(progs, R.progs, (unsigned)R.progs_n);
    b->progs_n = (uint8_t)R.progs_n;
    PUT(inc_words, R.inc_words, (unsigned)R.inc_words_n);
    memcpy(b->incs, R.incs, sizeof b->incs), b->incs_n = (uint8_t)R.incs_n;
    PUT(vloads, R.vloads, (unsigned)R.snap.vloads_n);
    b->vloads_n = (uint8_t)R.snap.vloads_n;
    b->segs = (uint32_t *)(void *)p, b->seg_rd = R.seg_rd;
    for (int i = 0; i < 16; i++)
        if (R.seg_rd >> i & 1) *(uint32_t *)(void *)p = R.seg0[i], p += 4, b->segs_n++;
    b->key = (uint16_t *)(void *)p;
    b->post = put_spans(b->key, R.rd, R.regs0, &b->key_n);
    /* the palette's records come back with its loads (rdp_tlut_load) */
    p = (uint8_t *)put_spans(b->post, b->wr & ~G(OG_TLUT), R.snap.regs, &b->post_n);
    sHead = (uint8_t *)(((uintptr_t)p + 31) & ~(uintptr_t)31);
    b->next = e->first, e->first = b;
    obj_stats[2]++;
}

void obj_rec_end(RspState *st) {
    rec_finish(st);
}

/* ---- lost vertices ---- */

/* a triangle (or G_CULLDL) outside the blocks may use vertex slots only they loaded: the loads run now */
void obj_lost(RspState *st) {
    static RspVtx save[RSP_VTX_MAX];
    uint32_t lost[2] = {st->vtx_lost[0], st->vtx_lost[1]};
    uint8_t lo = st->pend_lo, n = st->pend_n;
    uint32_t gm = st->geometry_mode;
    Mtx32 cur, old;
    memcpy(cur.m, st->model[st->model_top], sizeof cur.m);
    obj_stats[6]++;
    memcpy(save, st->vtx, sizeof save);
    st->vtx_lost[0] = st->vtx_lost[1] = 0;
    for (int i = 0; i < sLostN; i++) {
        const ObjLost *l = &sLost[i];
        for (int k = 0; k < l->b->vloads_n; k++) {
            uint32_t w0 = l->b->vloads[k].w0, m = w0 >> 24 & 15;
            if (w0 & VLOAD_ST) {
                uint32_t w1 = (uint32_t)(uintptr_t)l->b->vloads[k].src;
                RspVtx *v = &st->vtx[w0 & 0xFF];
                v->v.s = (int16_t)(w1 >> 16), v->v.t = (int16_t)w1, v->stamp = 0;
                continue;
            }
            /* under the matrix and lighting of their time, then moved to the matrix of now (rsp_rebase.c) */
            if (m) mtx_n64_read(l->mw[m - 1], old.m);
            else old = l->m0;
            memcpy(st->model[st->model_top], old.m, sizeof old.m);
            st->geometry_mode = (gm & ~(uint32_t)G_LIGHTING) | (w0 >> 28 & 1 ? G_LIGHTING : 0);
            st->lights_dirty = 1;
            rsp_load_vertices_at(st, w0 & 0xFFFFFF, l->b->vloads[k].src);
            memcpy(st->model[st->model_top], cur.m, sizeof cur.m);
            if (memcmp(&old, &cur, sizeof cur)) rsp_seam(st, old.m);
        }
    }
    st->geometry_mode = gm, st->lights_dirty = 1;
    for (int i = 0; i < RSP_VTX_MAX; i++)
        if (!(lost[i >> 5] >> (i & 31) & 1)) st->vtx[i] = save[i];
    st->pend_lo = lo, st->pend_n = n;
    sLostN = 0;
}

/* ---- replay ---- */

static int span_eq(const uint8_t *st, const uint16_t *k, int n) {
    for (; n; n--) {
        const uint16_t *p = (const uint16_t *)(const void *)(st + k[0]);
        unsigned c = k[1];
        k += 2;
        for (; c; c--)
            if (*p++ != *k++) return 0;
    }
    return 1;
}

static int key_eq(const RspState *st, const ObjBlock *b, const uint32_t tx[2]) {
    if (b->load_dep && (((b->load_dep & RSP_DEP_FADE) && b->fade_step != st->fade_step) ||
                        ((b->load_dep & RSP_DEP_TWO) && b->one_pass != st->one_pass)))
        return 0;
    if ((st->geometry_mode & b->gm_rd) != b->gm_val || (st->other_h & b->oh_rd) != b->oh_val ||
        (st->other_l & b->ol_rd) != b->ol_val)
        return 0;
    if (b->tex_rd && (tx[0] != b->key_tex[0] || tx[1] != b->key_tex[1])) return 0;
    if (b->prim_lod_rd && st->prim_lod != b->prim_lod) return 0;
    if (st->lights.count > b->lights_max) return 0;
    const uint32_t *s = b->segs;
    for (uint32_t m = b->seg_rd; m; m &= m - 1)
        if ((uint32_t)st->seg[__builtin_ctz(m)] != *s++) return 0;
    if (!span_eq((const uint8_t *)st, b->key, b->key_n)) return 0;
    s = b->inc_words;
    for (int i = 0; i < b->incs_n; i++) {
        const uint32_t *l = st->resolve(b->incs[i].w1, st->seg);
        if (!l) return 0;
        for (unsigned n = b->incs[i].n; n; n--)
            if (*l++ != *s++) return 0;
    }
    return 1;
}

static int replay(RspState *st, ObjBlock *b, const Gfx **pc, const Gfx **stack, int *depth) {
    if (*depth + b->frames_n > RSP_DL_DEPTH) return 0;
    uint32_t frame = frame_now();
    for (int i = 0; i < b->tex_n; i++) {
        TexEntry *t = b->tex[i];
        if (!t->used || t->gen != b->tex_gen[i]) {
            obj_stats[5]++;
            return 0;
        }
        t->last_frame = frame;
    }
    static Mtx32 own[OBJ_MTX];
    const uint32_t *mw[OBJ_MTX];
    Mtx32 entry;
    memcpy(entry.m, st->model[st->model_top], sizeof entry.m);
    const Mtx32 *mv[OBJ_MTX + 1];
    mv[0] = (const Mtx32 *)(const void *)st->model[st->model_top];
    for (int i = 0; i < b->mtx_n; i++) {
        const uint32_t *w = st->resolve(b->mtx[i].w1, st->seg);
        if (!w) return 0;
        mw[i] = w, mtx_n64_read(w, own[i].m), mv[i + 1] = &own[i];
    }
    ge_nds_dma_wait(); /* the previous block, which may be this one */
    if (b->lit) {
        send_lights(&st->lights);
        const uint8_t *amb = st->lights.slot[st->lights.count].col;
        if (amb[0] != b->amb[0] || amb[1] != b->amb[1] || amb[2] != b->amb[2]) {
            obj_stats[8]++;
            for (int i = 0; i < b->mats_n; i++) {
                if (!b->mats[i].emi) continue;
                uint32_t *w = &b->words[b->mats[i].emi];
                *w = emission(&b->mats[i], amb);
                ge_nds_dc_flush(w, 4);
            }
            memcpy(b->amb, amb, 3);
        }
    }
    if (b->clit_n) {
        obj_stats[7]++;
        light_clit(st, b->words, b->clit, b->clit_n, b->progs, mv, b->mtx_n);
        ge_nds_dc_flush(b->words, b->words_n * 4);
    }
    if (b->ids_n) {
        unsigned id = ge_nds_poly_world_take(b->ids_n);
        for (int i = 0; i < b->ids_n; i++) {
            uint32_t *w = &b->words[b->ids[i]];
            id = id + 1 < GE_POLY_ID_WORLD ? id + 1 : 0;
            *w = (*w & ~(63u << 24)) | id << 24;
            ge_nds_dc_flush(w, 4);
        }
    }
    for (int i = 0; i <= b->mtx_n; i++) send_mtx(mv[i]->m, i + 1, b->lit);
    GX(GX_MTX_MODE) = 2;
    ge_nds_dma_send(b->words, b->words_n);
    geo_guard(st);
    if (b->fog && !st->fog_sent && sReal->set_fog) {
        GeFog f;
        fog_build(st->fog_fm, st->fog_fo, st->fog_color, st->proj, &f);
        sReal->set_fog(sReal->ctx, &f);
        st->fog_sent = 1;
    }
    /* the registers the block wrote */
    if (b->mtx_ops) memcpy(st->model[st->model_top], own[b->mtx_ops - 1].m, sizeof own[0].m), st->lights_dirty = 1;
    st->geometry_mode = (st->geometry_mode & ~b->gm_wr) | b->gm_post;
    st->other_h = (st->other_h & ~b->oh_wr) | b->oh_post;
    st->other_l = (st->other_l & ~b->ol_wr) | b->ol_post;
    if (b->wr >> OG_TEX & 1)
        st->tex_on = (uint8_t)b->tex_post[0], st->tex_tile = (uint8_t)(b->tex_post[0] >> 8),
        st->tex_sc = (uint16_t)b->tex_post[1], st->tex_tc = (uint16_t)(b->tex_post[1] >> 16);
    if (b->wr >> OG_PRIM & 1) st->prim_lod = b->prim_lod_post;
    const uint16_t *k = b->post;
    for (int n = b->post_n; n; n--) {
        uint16_t *p = (uint16_t *)(void *)((uint8_t *)st + k[0]);
        unsigned c = k[1];
        k += 2;
        for (; c; c--) *p++ = *k++;
    }
    for (int i = 0; i < b->tluts_n; i++) rdp_tlut_load(&st->rdp, b->tluts[i].src, b->tluts[i].dest, b->tluts[i].count);
    /* vertex slots */
    uint32_t m0 = (uint32_t)b->vtx_mask, m1 = (uint32_t)(b->vtx_mask >> 32);
    if (!((st->vtx_lost[0] & ~m0) | (st->vtx_lost[1] & ~m1))) sLostN = 0;
    int kept = 0;
    for (int i = 0; i < sLostN; i++) /* those loaded over by this block */
        if (sLost[i].b->vtx_mask & ~b->vtx_mask) {
            if (kept != i) sLost[kept] = sLost[i];
            kept++;
        }
    sLostN = kept;
    if (sLostN == 16) obj_lost(st);
    ObjLost *l = &sLost[sLostN++];
    l->b = b, l->m0 = entry;
    for (int i = 0; i < b->mtx_n; i++) l->mw[i] = mw[i];
    st->vtx_lost[0] |= m0, st->vtx_lost[1] |= m1;
    /* the live path sends its state again */
    if (++st->shade_stamp == 0) st->shade_stamp = 1;
    st->poly_sent = -1, st->tex_dirty = 1, st->tex_bound_valid = 0, st->model_dirty = 1, st->tri_fast = 0;
    st->pend_n = 0, st->zseen = 1, st->tex_missing = 0;
    st->cnt.tris += b->tris;
    for (int i = 0; i < b->frames_n; i++) {
        stack[*depth + i] = b->frames[i];
        st->geo_static |= 1u << (*depth + 1 + i);
    }
    st->load_dep |= b->load_dep;
    *depth += b->frames_n;
    *pc = b->end_pc;
    obj_stats[0]++, obj_stats[1] += b->tris;
    return 1;
}

/* a start point (geo_start, outside the room): returns where the decoder goes on */
const Gfx *obj_start(RspState *st, const Gfx *pc, const Gfx **stack, int *depth) {
    if (!st->obj_on || st->in_sky) return pc;
    ObjPc *e = pc_find(pc);
    if (!e) return pc;
    uint32_t frame = frame_now();
    if (e->skip_until && (int32_t)(frame - e->skip_until) < 0) return pc;
    uint32_t tx[2];
    TEXW(st, tx);
    float cell = st->lod_px && e->lod_r ? lod_cell(st, e) : 0;
    int variants = 0;
    ObjBlock *b = e->first, **link = &e->first, *old = 0;
    for (; b; link = &b->next, b = b->next, variants++)
        if (key_eq(st, b, tx)) {
            if (lod_fits(b->lod, cell)) break;
            if (!old) old = b;
        }
    if (b) {
        if (replay(st, b, &pc, stack, depth)) {
            if (e->hits < 0xFFFF) e->hits++;
            return pc;
        }
        *link = b->next; /* a texture moved: record it again */
    } else if (variants >= OBJ_VARIANTS || (e->recs >= 6 && e->hits < e->recs * 2u)) {
        /* an entry state that keeps changing */
        e->skip_until = frame + 300, e->recs = e->hits = 0;
        if (variants >= OBJ_VARIANTS) e->first = 0;
        return pc;
    }
    if (sRecFrame != frame) sRecFrame = frame, sRecCount = 0;
    if (old && sRecCount >= OBJ_REC_LOD) { /* only finer or coarser than now: it does until its turn */
        (void)replay(st, old, &pc, stack, depth);
        return pc;
    }
    if (sRecCount >= OBJ_REC_FRAME) return pc;
    if (frame != e->rec_frame) { /* a color that changes every frame (fades) */
        e->streak = frame - e->rec_frame == 1 ? e->streak + 1 : 0;
        e->rec_frame = frame;
        if (e->streak >= OBJ_STREAK) {
            e->skip_until = frame + OBJ_REST, e->streak = 0;
            return pc;
        }
    }
    int lod = 0;
    while (lod < 12 && (float)(2 << lod) <= cell) lod++;
    rec_begin(st, e, pc, *depth, lod);
    return pc;
}

static void rec_set_depth(void *ctx, int m, int32_t d) {
    ge_nds_dma_wait();
    sReal->set_depth(ctx, m, d);
}
static void rec_rect(void *ctx, const GeRect *r) {
    obj_rec_abort();
    sSt->be->rect(ctx, r);
}
static void rec_proj(void *ctx, const int32_t m[16]) {
    obj_rec_abort();
    sSt->be->load_projection(ctx, m);
}
static void rec_vp(void *ctx, int x, int y, int w, int h) {
    obj_rec_abort();
    sSt->be->set_viewport(ctx, x, y, w, h);
}

void obj_backend_init(void) {
    sObjBe = *sReal;
    sObjBe.triangle = rec_triangle;
    sObjBe.load_modelview = rec_modelview;
    sObjBe.set_poly = rec_set_poly;
    sObjBe.set_poly_equal = rec_poly_equal;
    sObjBe.set_poly_fog = rec_poly_fog;
    sObjBe.bind_texture = rec_bind;
    sObjBe.set_depth = rec_set_depth;
    sObjBe.rect = rec_rect;
    sObjBe.load_projection = rec_proj;
    sObjBe.set_viewport = rec_vp;
}

#endif
