/*
 * Static room geometry cache (GEO_CACHE): runs of room display-list commands translated once into GE commands,
 * then sent again by DMA in later frames, the decoder skipping them.
 *
 * A block starts at a point of a room display list in static memory (a G_DL target in segment 2-5, the command
 * after a G_CULLDL that did not cull, the command after a call into a per-frame list returns) and ends at a
 * barrier: a G_CULLDL (evaluated every frame with the frame's camera), a call into a list outside segments 2-5
 * (texture scrolls, per-frame colors: run every frame), or the end of the list it started in. While a block is
 * recorded the decoder runs as usual, but the backend's GE commands go to the block's buffer (ge_rec_ptr), which
 * is sent at the end.
 *
 * Its output is a function of the display-list words (static: dropped when a DMA rewrites them), the textures it
 * binds (texture cache entries, checked by generation) and the decoder state it starts from: a block is kept per
 * entry state (the RspState fields that can matter, compared whole) and leaves behind the state it left when it
 * was recorded (RspState and the backend's). What depends on the camera or the frame aborts the recording (layers,
 * decals, rectangles, projection, viewport and segment changes, addresses outside segments 2-5); the frame's fog
 * and polygon IDs are redone at each replay.
 */
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include "rsp_priv.h"
#include "geo_cache.h"
#include "ge_nds.h"
#include "tex_cache.h"
#include "rsp_fog.h"
#include "rsp_light.h"

#ifdef GEO_CACHE

#define GEO_ARENA_BYTES (1024u * 1024u)
#define GEO_MIN_FREE (48u * 1024u) /* a recording starts only with this much room */
#define GEO_PCS 512                /* start points known (power of two) */
#define GEO_TEX 24                 /* textures one block may use */
#define GEO_PATCH 2048             /* polygon attributes (world IDs) per block */
#define GEO_FRAMES 8               /* display-list frames a block may leave pushed */
#define GEO_MIN_TRIS 4             /* smaller blocks are not worth their bookkeeping */
#define GEO_LIT 4096               /* lit vertex colors per block */
#define GEO_PROGS 16               /* combiners of a block's lit vertices */

/* a lit vertex's color word: relit at replay when the lights changed. src: normal x, y, z, alpha;
 * prog 0xFF: a copy of the color word at offset from (second texture pass) */
typedef struct {
    uint16_t off;
    uint8_t prog, pad;
    uint32_t src;
} GeoLit;

/* the part of RspState a block's output may depend on: [geometry_mode, geo_rec), volatile fields cleared */
#define KEY_START offsetof(RspState, geometry_mode)
#define KEY_END offsetof(RspState, geo_rec)
#define KEY_BYTES ((KEY_END - KEY_START + 3) & ~3u)

typedef struct GeoBlock {
    struct GeoBlock *next; /* variants of the same start point */
    uint32_t hash, mask;
    uint32_t words_n, tris, uses;
    const Gfx *end_pc;
    uint8_t frames_n, fog, tex_n, resume; /* resume: ends at triangles drawn live (geo_resume after them) */
    uint16_t patch_n;
    uint8_t id_base; /* the world polygon ID counter the patched words were numbered from (0xFF: not yet) */
    uint16_t *patch; /* word offsets, after the words in the arena */
    uint16_t lit_n, progs_n;
    GeoLit *lit;          /* after the patch list */
    CcProg *progs;        /* after the lit list */
    RspLights lights;     /* the lights the color words hold */
    const Gfx *frames[GEO_FRAMES];
    TexEntry *tex[GEO_TEX];
    uint32_t tex_gen[GEO_TEX];
    uintptr_t seg[4]; /* segments 2-5 when recorded */
    uint64_t vtx_mask; /* the vertex slots the block loaded */
    GeNdsState ge;
    RspState post;
    uint32_t key[KEY_BYTES / 4];
    uint32_t *words; /* follow the block in the arena */
} GeoBlock;

typedef struct {
    const Gfx *pc;
    GeoBlock *first;
    uint16_t recs, hits;
    uint32_t skip_until; /* frame */
    uint32_t mask;       /* state groups the code from pc writes before it reads them: not part of the key */
    uint8_t mask_known;
} GeoPc;

static uint8_t *sArena, *sHead, *sEnd;
static GeoPc sPcs[GEO_PCS];
static RspState *sSt;
static const GeBackend *sReal;
static GeBackend sRecBe, sGuardBe;

/* recording */
uint32_t *ge_rec_ptr;
static uint32_t *sRecEnd;
static GeoBlock *sRec;
static GeoPc *sRecPc;
static int sRecD0, sRecFogWas;
static uint32_t sRecDegraded;
static uint64_t sRecVtx; /* vertex slots loaded since the block began */
static TexEntry *sRecTex[GEO_TEX];
static uint8_t sEndResume;
static uint32_t sRecW, sRecR; /* state groups written before read / read before written, until the first draw */
static uint8_t sRecDrawn;
static uint16_t sRecPatch[GEO_PATCH];
static GeoLit sRecLit[GEO_LIT];
static CcProg sRecProgs[GEO_PROGS];
static uint32_t sRecLitN, sRecProgsN, sRecProgStamp;
static uint64_t sRecLitVtx; /* vertex slots loaded with lighting on */
static int32_t sRecPrevOff[3]; /* the color words of the last triangle's vertices that were relit, -1 none */

/* DMA ranges of the static data the cached blocks read: a DMA over one drops the cache */
#define GEO_RANGES 8
static struct {
    uintptr_t lo, hi;
} sRanges[GEO_RANGES];
static int sRangesN;

unsigned geo_stats[10]; /* blocks replayed, triangles replayed, blocks recorded, aborted */

static uint32_t frame_now(void) {
    return sSt->tcache->frame;
}

static void drop_all(void) {
    geo_stats[8]++;
    ge_nds_dma_wait();
    memset(sPcs, 0, sizeof sPcs);
    sHead = sArena;
    sRangesN = 0;
}

static void tmpl_init(void);

void geo_init(RspState *st) {
    sSt = st;
    sReal = st->be;
#if defined(OBJ_CACHE) && defined(OBJ_ROOM)
    obj_init(st, sReal); /* the room too */
    st->geo_on = 1;
    return;
#endif
    sArena = malloc(GEO_ARENA_BYTES);
    if (!sArena) return;
    sEnd = sArena + GEO_ARENA_BYTES;
    drop_all();
    tmpl_init();
    st->geo_on = 1;
#ifdef OBJ_CACHE
    obj_init(st, sReal);
#endif
}

/* the game rewrote [start, start + size) (a DMA): blocks reading it are dropped */
void geo_invalidate_range(const void *start, uint32_t size) {
    uintptr_t lo = (uintptr_t)start, hi = lo + size;
#ifdef OBJ_CACHE
    obj_invalidate_range(lo, hi);
#endif
    for (int i = 0; i < sRangesN; i++)
        if (lo < sRanges[i].hi && sRanges[i].lo < hi) {
            drop_all();
            return;
        }
}

static void range_add(uintptr_t p) {
    for (int i = 0; i < sRangesN; i++) {
        /* the same file: within 1 MB of a known range */
        if (p + (256u << 10) >= sRanges[i].lo && p < sRanges[i].hi + (256u << 10)) {
            if (p < sRanges[i].lo) sRanges[i].lo = p;
            if (p + 64 > sRanges[i].hi) sRanges[i].hi = p + 64;
            return;
        }
    }
    if (sRangesN < GEO_RANGES) {
        sRanges[sRangesN].lo = p, sRanges[sRangesN].hi = p + 64;
        sRangesN++;
    } else {
        /* merge into the first: larger, still correct */
        if (p < sRanges[0].lo) sRanges[0].lo = p;
        if (p + 64 > sRanges[0].hi) sRanges[0].hi = p + 64;
    }
}

static GeoPc *pc_find(const Gfx *pc, int add) {
    unsigned h = ((uintptr_t)pc >> 3) * 2654435761u >> 23;
    for (unsigned n = 0; n < GEO_PCS; n++, h = (h + 1) & (GEO_PCS - 1)) {
        GeoPc *e = &sPcs[h];
        if (e->pc == pc) return e;
        if (!e->pc) {
            if (!add) return 0;
            e->pc = pc;
            return e;
        }
    }
    return 0;
}

/* State groups a block may overwrite before anything reads them (geo_rec_rdp): bits 0-7 tile i's parameters
 * (G_SETTILE), 8-15 its size (G_SETTILESIZE), then the texture image, combine, prim, env, other modes (whole),
 * G_TEXTURE and the two loaded TMEM halves. */
enum { GM_IMG = 1u << 16, GM_COMB = 1u << 17, GM_PRIM = 1u << 18, GM_ENV = 1u << 19, GM_OM = 1u << 20,
       GM_TEX = 1u << 21, GM_LOAD0 = 1u << 22 };

/* clears the masked groups of a key image (k: the image's start, KEY_START) */
static void key_clear(uint8_t *k, uint32_t mask) {
#define CLRF(f) memset(k + offsetof(RspState, f) - KEY_START, 0, sizeof(((RspState *)0)->f))
    for (int i = 0; i < 8; i++) {
        uint8_t *t = k + offsetof(RspState, rdp.tile) - KEY_START + i * sizeof(RdpTile);
        if (mask >> i & 1) memset(t, 0, offsetof(RdpTile, uls));
        if (mask >> (8 + i) & 1) memset(t + offsetof(RdpTile, uls), 0, sizeof(RdpTile) - offsetof(RdpTile, uls));
    }
    if (mask & GM_IMG) CLRF(rdp.img), CLRF(rdp.img_siz), CLRF(rdp.img_width);
    if (mask & GM_COMB) CLRF(combine);
    if (mask & GM_PRIM) CLRF(prim), CLRF(prim_lod);
    if (mask & GM_ENV) CLRF(env);
    if (mask & GM_OM) CLRF(other_h), CLRF(other_l);
    if (mask & GM_TEX) CLRF(tex_on), CLRF(tex_tile), CLRF(tex_sc), CLRF(tex_tc);
    if (mask & GM_LOAD0) CLRF(rdp.loaded[0]);
    if (mask & (GM_LOAD0 << 1)) CLRF(rdp.loaded[1]);
#undef CLRF
}

static uint32_t key_mask(uint32_t *out, uint32_t mask) {
    key_clear((uint8_t *)out, mask);
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < KEY_BYTES / 4; i++) h = (h ^ out[i]) * 16777619u;
    return h;
}

/* the entry state as compared: the fields that cannot change the block's output cleared */
static uint32_t canon(const RspState *st, uint32_t *out, uint32_t mask) {
    uint8_t *k = (uint8_t *)out;
    memcpy(k, (const uint8_t *)st + KEY_START, KEY_END - KEY_START);
#define CLR(f) memset(k + offsetof(RspState, f) - KEY_START, 0, sizeof st->f)
    CLR(proj);
    if (st->model_top + 1 < RSP_MTX_DEPTH)
        memset(k + offsetof(RspState, model) + sizeof(st->model[0]) * (st->model_top + 1) - KEY_START, 0,
               sizeof(st->model[0]) * (RSP_MTX_DEPTH - 1 - st->model_top));
    CLR(zseen_prev), CLR(sky_layer), CLR(sky_top), CLR(ovl_layer), CLR(rdp.tlut_gen);
    CLR(lights), CLR(light_coeff), CLR(lights_dirty); /* lit colors are redone at replay */
    CLR(shade_stamp), CLR(prog), CLR(prog_stamp), CLR(prog_combine), CLR(prog_prim), CLR(prog_env);
    CLR(prog_lod), CLR(prog_two), CLR(prog_valid), CLR(tcache);
    CLR(cc_memo_in), CLR(cc_memo_out), CLR(cc_memo_stamp), CLR(cc_memo_valid);
    CLR(fog_color), CLR(fog_fm), CLR(fog_fo), CLR(fog_sent), CLR(in_room), CLR(in_sky), CLR(room_seen);
    CLR(bg_now), CLR(bg_prev), CLR(cap_addr), CLR(cap_bytes), CLR(cap_rects), CLR(cap_tex);
    CLR(portal_addr), CLR(portal_w), CLR(portal_h), CLR(portal_rec), CLR(portal_drawn), CLR(cnt);
    CLR(cimg), CLR(zimg); /* SETCIMG / SETZIMG inside a block abort it */
    CLR(pend_lo), CLR(pend_n), CLR(lookat); /* G_TEXTURE_GEN inside a block aborts it */
    CLR(tex_white); /* a scratch copy: no start point while it is bound (geo_start) */
#undef CLR
    for (unsigned i = KEY_END - KEY_START; i < KEY_BYTES; i++) k[i] = 0;
    return key_mask(out, mask);
}

/* The same key read in place, without the copy: sTmpl holds canon()'s cleared bytes as 0 (model_top's
 * matrices aside), the masked groups lie in [MW0, MW1) and get a template per call. */
#define KW (KEY_BYTES / 4)
#define MW0 ((offsetof(RspState, rdp.img) - KEY_START) / 4)
#define MW1 ((offsetof(RspState, tex_dirty) - KEY_START + 3) / 4)
#define MDL ((offsetof(RspState, model) - KEY_START) / 4)
static uint32_t sTmpl[KW];

#define W1A ((offsetof(RspState, rdp.img) - KEY_START) / 4)
#define W1B ((offsetof(RspState, rdp.tlut) - KEY_START) / 4)
#define W2A ((offsetof(RspState, tex_on) - KEY_START) / 4)
#define W2B ((offsetof(RspState, tex_dirty) - KEY_START + 3) / 4)
#define MDLB (MDL + RSP_MTX_DEPTH * 16)
/* the word ranges compare() reads: [a, b), kind 1 in the masked windows, 2 the model stack */
#define RUNS_MAX 96
static struct {
    uint16_t a, b;
    uint8_t kind;
} sRuns[RUNS_MAX];
static int sRunsN;

static void run_add(unsigned a, unsigned b, int kind) {
    if (sRunsN < RUNS_MAX) sRuns[sRunsN].a = (uint16_t)a, sRuns[sRunsN].b = (uint16_t)b, sRuns[sRunsN++].kind = (uint8_t)kind;
}

static void tmpl_init(void) {
    RspState *ones = malloc(sizeof *ones);
    if (!ones) return;
    memset(ones, 0xFF, sizeof *ones);
    ones->model_top = RSP_MTX_DEPTH - 1;
    canon(ones, sTmpl, 0);
    free(ones);
    /* model_top itself is keyed */
    sTmpl[(offsetof(RspState, model_top) - KEY_START) / 4] = 0xFFFFFFFFu;
    sRunsN = 0;
    unsigned i = 0;
    while (i < KW) {
        if (i == MDL) {
            run_add(MDL, MDLB, 2), i = MDLB;
        } else if (i == W1A || i == W2A) {
            unsigned e = i == W1A ? W1B : W2B;
            run_add(i, e, 1), i = e;
        } else if (!sTmpl[i]) {
            i++;
        } else {
            unsigned a = i;
            while (i < KW && sTmpl[i] && i != MDL && i != W1A && i != W2A) i++;
            run_add(a, i, 0);
        }
    }
    if (sRunsN == RUNS_MAX) sRunsN = 0; /* cannot happen: every start point records, nothing replays */
}

/* the masked windows' template: sTmpl with the mask's groups cleared */
static const uint32_t *mask_tmpl(uint32_t *mt, uint32_t mask) {
    if (!mask) return sTmpl + MW0;
    memcpy(mt + (W1A - MW0), sTmpl + W1A, (W1B - W1A) * 4);
    memcpy(mt + (W2A - MW0), sTmpl + W2A, (W2B - W2A) * 4);
    key_clear((uint8_t *)mt - MW0 * 4, mask);
    return mt;
}

/* the state equals a key image made by canon() with the same mask (words outside the runs are 0 in both) */
static int key_eq(const RspState *st, const uint32_t *mt, const uint32_t *key) {
    const uint32_t *sw = (const uint32_t *)(const void *)((const uint8_t *)st + KEY_START);
    if (!sRunsN) return 0;
    for (int r = 0; r < sRunsN; r++) {
        unsigned i = sRuns[r].a, e = sRuns[r].b;
        switch (sRuns[r].kind) {
            case 0:
                for (; i < e; i++)
                    if ((sw[i] & sTmpl[i]) != key[i]) return 0;
                break;
            case 1:
                for (; i < e; i++)
                    if ((sw[i] & mt[i - MW0]) != key[i]) return 0;
                break;
            default: /* the matrices up to model_top (the key's are 0 past its own model_top, compared later) */
                e = MDL + (unsigned)(st->model_top + 1) * 16;
                for (; i < e; i++)
                    if (sw[i] != key[i]) return 0;
                break;
        }
    }
    return 1;
}

/* ---- recording ---- */

static void rec_stop(void) {
    ge_rec_ptr = 0;
    sSt->geo_rec = 0;
    sSt->be = sReal;
    sSt->tcache->log = 0;
}

/* the commands recorded so far go to the GE now; the rest of the block runs as usual */
void geo_rec_abort(void) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_abort();
        return;
    }
#endif
    if (!sRec) return;
    GeoBlock *b = sRec;
    uint32_t n = (uint32_t)(ge_rec_ptr - b->words);
    rec_stop();
    ge_nds_dc_flush(b->words, n * 4);
    ge_nds_dma_send(b->words, n);
    ge_nds_dma_wait(); /* the arena space is given back */
    if (sRecFogWas) sSt->fog_sent = 1;
    sRecPc->skip_until = frame_now() + 120;
    sSt->be = sReal;
    geo_stats[6] += 0x10000;
    sRec = 0;
    geo_stats[3]++;
}

uint32_t *ge_rec_take(uint32_t n) {
    if (ge_rec_ptr + n > sRecEnd) {
        geo_rec_abort();
        return 0;
    }
    uint32_t *q = ge_rec_ptr;
    ge_rec_ptr += n;
    return q;
}

#define GX_POLYGON_ATTR 0x29
void ge_rec_gx1(uint32_t id, uint32_t p) {
    uint32_t *q = ge_rec_take(2);
    if (!q) {
        extern void ge_gx1(uint32_t id, uint32_t p);
        ge_gx1(id, p);
        return;
    }
    q[0] = id, q[1] = p;
    if (id == GX_POLYGON_ATTR && ((p >> 24) & 63) < GE_POLY_ID_WORLD) {
        if (sRec->patch_n < GEO_PATCH && q + 1 - sRec->words < 0x10000)
            sRecPatch[sRec->patch_n++] = (uint16_t)(q + 1 - sRec->words);
        else geo_rec_abort(); /* (after q was written: the abort sends it) */
    }
}

void ge_rec_mtx(const int32_t m[16]) {
    uint32_t *q = ge_rec_take(17);
    if (!q) {
        extern void ge_gx1(uint32_t id, uint32_t p);
        ge_gx1(0x16, (uint32_t)m[0]); /* MTX_LOAD_4x4, one parameter at a time */
        for (int i = 1; i < 16; i++) *(volatile uint32_t *)(0x04000400 + 0x16 * 4) = (uint32_t)m[i];
        return;
    }
    q[0] = 0x16;
    for (int i = 0; i < 16; i++) q[1 + i] = (uint32_t)m[i];
}

/* recording: a vertex load, triangles, a matrix, an address */
void geo_rec_vtx(uint32_t w0, uint32_t w1) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_vtx(sSt, w0, w1);
        return;
    }
#endif
    (void)w1;
    uint32_t n = (w0 >> 12) & 0xFF, end = (w0 >> 1) & 0x7F;
    if (n > end || end > RSP_VTX_MAX) return;
    uint64_t m = n >= 64 ? ~0ull : ((1ull << n) - 1);
    sRecVtx |= m << (end - n);
    if (sSt->geometry_mode & G_LIGHTING) sRecLitVtx |= m << (end - n);
    else sRecLitVtx &= ~(m << (end - n));
}

void geo_rec_mtx(uint32_t w0, uint32_t w1) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_mtx(sSt, w0, w1);
        return;
    }
#endif
    (void)w0, (void)w1;
    geo_rec_abort(); /* lit colors are redone with the block's one matrix */
}

void geo_rec_pop(void) {
    if (sSt->geo_rec == 2) geo_rec_abort();
}

void geo_rec_gm(uint32_t w0, uint32_t w1) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_gm(w0, w1);
        return;
    }
#endif
    (void)w0, (void)w1;
}

void geo_rec_tri_done(RspState *st, const Gfx *pc, const Gfx **stack, int depth) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_tri_done(st, pc, stack, depth);
        return;
    }
#endif
    (void)st, (void)pc, (void)stack, (void)depth;
}

static int loaded(uint32_t i) {
    i >>= 1;
    return i < 64 && (sRecVtx >> i & 1);
}

/* recording, before the first triangle: what an RDP command writes or reads of the state groups */
void geo_rec_rdp(uint32_t op, uint32_t w0, uint32_t w1) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_rdp(sSt, op, w0, w1);
        return;
    }
#endif
    if (sRecDrawn) return;
    (void)w0;
#define WR(g) (sRecW |= (g) & ~sRecR)
#define RD(g) (sRecR |= (g) & ~sRecW)
    uint32_t t = (w1 >> 24) & 7;
    switch (op) {
        case G_SETTILE: WR(1u << t); break;
        case G_SETTILESIZE: WR(0x100u << t); break;
        case G_SETTIMG: WR(GM_IMG); break;
        case G_LOADBLOCK:
        case G_LOADTILE:
            RD(1u << t), RD(GM_IMG);
            WR(GM_LOAD0 << (sSt->rdp.tile[t].tmem != 0));
            break;
        case G_LOADTLUT: RD(1u << t), RD(GM_IMG); break;
        case G_SETCOMBINE: WR(GM_COMB); break;
        case G_SETPRIMCOLOR: WR(GM_PRIM); break;
        case G_SETENVCOLOR: WR(GM_ENV); break;
        case G_RDPSETOTHERMODE: WR(GM_OM); break;
        case G_TEXTURE: WR(GM_TEX); break;
        default: break;
    }
#undef WR
#undef RD
}

/* triangles that depend on the camera (decals, no-z layers) end the block: they are drawn live, and the next
 * state command may start another block (geo_resume). w1 bit 31: two triangles. */
void geo_rec_tri(RspState *st, uint32_t w0, uint32_t w1, const Gfx *at, const Gfx **stack, int depth) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_tri(st, w0, w1, at, stack, depth);
        return;
    }
#endif
    uint32_t l = st->other_l;
    sRecDrawn = 1; /* a draw reads everything */
    if (st->geometry_mode & G_TEXTURE_GEN) { /* follows the camera (lookat) */
        geo_rec_abort();
        return;
    }
    if ((l & ZMODE_DEC) == ZMODE_DEC || !(st->geometry_mode & G_ZBUFFER) || !(l & Z_CMP)) {
        sEndResume = 1;
        geo_end(st, at, stack, depth);
        sEndResume = 0;
        st->geo_resume = 1;
        return;
    }
    int ok = loaded(w0 >> 16 & 0xFF) && loaded(w0 >> 8 & 0xFF) && loaded(w0 & 0xFF);
    if (w1 >> 31) ok = ok && loaded(w1 >> 16 & 0xFF) && loaded(w1 >> 8 & 0xFF) && loaded(w1 & 0xFF);
    if (!ok) geo_rec_abort(); /* a vertex loaded before the block: not part of its key */
}

const Gfx *geo_resume(RspState *st, const Gfx *pc, const Gfx **stack, int *depth) {
    int why = st->geo_resume;
    st->geo_resume = 0;
#ifdef OBJ_CACHE
    if (OBJ_HERE(st)) return geo_start(st, pc, stack, depth);
#endif
    if (!st->in_room || why == 2) return pc; /* 2: a decal drawn live, objects only */
    return geo_start(st, pc, stack, depth);
}

/* the color words of a recorded triangle (q: its 15 words): lit ones are noted to be relit at replay */
void geo_rec_colors(const uint32_t *q, const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    const GeVtx *v[3] = {a, b, c};
    const uint8_t *base = (const uint8_t *)&sSt->vtx[0].shaded;
    int32_t offs[3];
    for (int k = 0; k < 3; k++) {
        uint32_t off = (uint32_t)(q - sRec->words) + (uint32_t)k * 5 + 1;
        uintptr_t d = (uintptr_t)v[k] - (uintptr_t)base;
        offs[k] = -1;
        if (d < sizeof sSt->vtx && d % sizeof(RspVtx) == 0) {
            unsigned i = d / sizeof(RspVtx);
            if (!(sRecLitVtx >> i & 1)) continue; /* its color comes from the display list */
            if (!sRecProgsN || sRecProgStamp != sSt->prog_stamp) {
                if (sRecProgsN && !memcmp(&sRecProgs[sRecProgsN - 1], &sSt->prog, sizeof(CcProg))) {
                    sRecProgStamp = sSt->prog_stamp;
                } else if (sRecProgsN == GEO_PROGS) {
                    geo_rec_abort();
                    return;
                } else {
                    memcpy(&sRecProgs[sRecProgsN++], &sSt->prog, sizeof(CcProg));
                    sRecProgStamp = sSt->prog_stamp;
                }
            }
            const RspVtx *r = &sSt->vtx[i];
            if (sRecLitN == GEO_LIT || off > 0xFFFF) {
                geo_rec_abort();
                return;
            }
            GeoLit *l = &sRecLit[sRecLitN++];
            l->off = (uint16_t)off, l->prog = (uint8_t)(sRecProgsN - 1);
            l->src = (uint32_t)(uint8_t)r->nx | (uint32_t)(uint8_t)r->ny << 8 | (uint32_t)(uint8_t)r->nz << 16 |
                     (uint32_t)r->v.a << 24;
            offs[k] = (int32_t)off;
        } else if (sRecPrevOff[k] >= 0) {
            /* a copy of a shaded vertex (second texture pass): the same color as the last triangle's */
            if (sRecLitN == GEO_LIT || off > 0xFFFF) {
                geo_rec_abort();
                return;
            }
            GeoLit *l = &sRecLit[sRecLitN++];
            l->off = (uint16_t)off, l->prog = 0xFF, l->src = (uint32_t)sRecPrevOff[k];
            offs[k] = -1;
        }
    }
    for (int k = 0; k < 3; k++) sRecPrevOff[k] = offs[k];
}

void geo_rec_addr(uint32_t w1, const void *p) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_addr(w1, p);
        return;
    }
#endif
    if (!GEO_STATIC(w1)) {
        geo_rec_abort();
        return;
    }
    range_add((uintptr_t)p);
}

static void rec_begin(RspState *st, GeoPc *e, const Gfx *pc, int depth, const uint32_t *key, uint32_t hash) {
    if ((uint32_t)(sEnd - sHead) < GEO_MIN_FREE) {
        drop_all();
        e = pc_find(pc, 1);
        if (!e) return;
    }
    GeoBlock *b = (GeoBlock *)(void *)sHead;
    b->next = 0;
    b->hash = hash;
    b->mask = e->mask_known ? e->mask : 0;
    b->words_n = b->tris = b->uses = 0;
    b->patch_n = 0;
    b->id_base = 0xFF;
    b->tex_n = 0;
    b->fog = 0;
    memcpy(b->key, key, KEY_BYTES);
    for (int i = 0; i < 4; i++) b->seg[i] = st->seg[2 + i];
    b->words = (uint32_t *)(void *)(sHead + ((sizeof(GeoBlock) + 31) & ~31u));
    sRec = b, sRecPc = e;
    range_add((uintptr_t)pc);
    sRecD0 = depth;
    st->geo_d0 = (int8_t)depth;
    sRecVtx = 0, sRecLitVtx = 0;
    sRecW = sRecR = 0, sRecDrawn = 0;
    sRecLitN = sRecProgsN = 0;
    sRecPrevOff[0] = sRecPrevOff[1] = sRecPrevOff[2] = -1;
    b->lit_n = b->progs_n = 0;
    memcpy(&b->lights, &st->lights, sizeof b->lights);
    ge_rec_ptr = b->words;
    sRecEnd = (uint32_t *)(void *)sEnd;
    b->tris = st->cnt.tris; /* the count at the start, until geo_end */
    /* the block's own fogged triangles ask for the fog again (geo_end: b->fog) */
    sRecFogWas = st->fog_sent;
    st->fog_sent = 0;
    st->tcache->log = sRecTex, st->tcache->log_n = 0, st->tcache->log_max = GEO_TEX;
    sRecDegraded = st->tcache->degraded;
    st->geo_rec = 1;
    st->be = &sRecBe;
    geo_stats[4]++;
    e->recs++;
}

/* the block ends before the command at end_pc, with the display-list stack as it is */
void geo_end(RspState *st, const Gfx *end_pc, const Gfx **stack, int depth) {
#ifdef OBJ_CACHE
    if (sSt->geo_rec == 2) {
        obj_rec_end(st);
        return;
    }
#endif
    GeoBlock *b = sRec;
    if (!b) {
        rec_stop();
        return;
    }
    uint32_t n = (uint32_t)(ge_rec_ptr - b->words);
    rec_stop();
    sRec = 0;
    b->tris = st->cnt.tris - b->tris;
    b->words_n = n;
    ge_nds_dc_flush(b->words, n * 4);
    ge_nds_dma_send(b->words, n);
    st->be = &sGuardBe;
    range_add((uintptr_t)end_pc);
    int fog = st->fog_sent;
    if (sRecFogWas) st->fog_sent = 1;
    int keep = b->tris >= GEO_MIN_TRIS && depth - sRecD0 <= GEO_FRAMES && depth >= sRecD0 &&
               st->tcache->degraded == sRecDegraded && st->tcache->log_n < GEO_TEX && !st->tex_missing;
    if (!keep) {
        if (b->tris < GEO_MIN_TRIS) geo_stats[5]++;
        else if (st->tcache->degraded != sRecDegraded || st->tcache->log_n >= GEO_TEX || st->tex_missing) geo_stats[6]++;
        else geo_stats[6]++;
        ge_nds_dma_wait(); /* the arena space is given back */
        sRecPc->skip_until = frame_now() + (b->tris < GEO_MIN_TRIS ? 600 : 60);
        return;
    }
    b->fog = (uint8_t)fog;
    b->resume = sEndResume;
    {
        /* the groups this run wrote before reading: the start point's mask; a recording that read one the mask
         * left out of the key (other control flow) narrows it and drops the variants keyed without it */
        uint32_t w = sRecW;
        if (!sRecPc->mask_known) {
            sRecPc->mask = w, sRecPc->mask_known = 1;
        } else if (sRecPc->mask & ~w) {
            sRecPc->mask &= w, sRecPc->first = 0;
            ge_nds_dma_wait(); /* this one's key lacks those groups too: not kept */
            return;
        }
        if (b->mask != sRecPc->mask) {
            /* recorded with a larger key: narrow it to the mask (b->mask is always a subset) */
            b->mask = sRecPc->mask;
            b->hash = key_mask(b->key, b->mask);
        }
    }
    b->end_pc = end_pc;
    b->vtx_mask = sRecVtx;
    b->frames_n = (uint8_t)(depth - sRecD0);
    for (int i = 0; i < b->frames_n; i++) b->frames[i] = stack[sRecD0 + i];
    b->tex_n = (uint8_t)st->tcache->log_n;
    for (int i = 0; i < b->tex_n; i++) b->tex[i] = sRecTex[i], b->tex_gen[i] = sRecTex[i]->gen;
    ge_nds_state_get(&b->ge);
    memcpy(&b->post, st, sizeof *st);
    sHead = (uint8_t *)(b->words + n);
    if ((uint32_t)(sEnd - sHead) < b->patch_n * 2u + 32) { /* no room for the patch list: not kept */
        ge_nds_dma_wait();
        return;
    }
    b->patch = (uint16_t *)(void *)sHead;
    memcpy(b->patch, sRecPatch, b->patch_n * 2u);
    sHead += b->patch_n * 2u;
    sHead = (uint8_t *)(((uintptr_t)sHead + 31) & ~(uintptr_t)31);
    {
        uint32_t need = sRecLitN * sizeof(GeoLit) + sRecProgsN * sizeof(CcProg) + 64;
        if ((uint32_t)(sEnd - sHead) < need) {
            ge_nds_dma_wait();
            return;
        }
        b->lit = (GeoLit *)(void *)sHead;
        memcpy(b->lit, sRecLit, sRecLitN * sizeof(GeoLit));
        sHead += sRecLitN * sizeof(GeoLit);
        sHead = (uint8_t *)(((uintptr_t)sHead + 3) & ~(uintptr_t)3);
        b->progs = (CcProg *)(void *)sHead;
        memcpy(b->progs, sRecProgs, sRecProgsN * sizeof(CcProg));
        sHead += sRecProgsN * sizeof(CcProg);
        sHead = (uint8_t *)(((uintptr_t)sHead + 31) & ~(uintptr_t)31);
        b->lit_n = (uint16_t)sRecLitN, b->progs_n = (uint16_t)sRecProgsN;
    }
    b->next = sRecPc->first;
    sRecPc->first = b;
    geo_stats[2]++;
}

/* recording: a call into a per-frame list */
void geo_rec_dyn(RspState *st, uint32_t w0, uint32_t w1, const Gfx *at, const Gfx **stack, int depth) {
#ifdef OBJ_CACHE
    if (st->geo_rec == 2 && obj_rec_inc(st, w0, w1)) return;
#endif
    (void)w0, (void)w1;
    geo_end(st, at, stack, depth);
}

/* ---- replay ---- */

/* the DMA may still feed the GXFIFO: anything else for the GE waits for it first (sGuardBe) */
static void guard_off(void) {
    ge_nds_dma_wait();
    sSt->be = sReal;
}

void geo_guard(RspState *st) {
    st->be = &sGuardBe;
}

/* the lights a lit color reads: the directional ones and the ambient after them */
static int lights_eq(const RspLights *a, const RspLights *b) {
    return a->count == b->count && !memcmp(a->slot, b->slot, sizeof(RspLight) * (unsigned)(a->count + 1));
}

static int replay(RspState *st, GeoBlock *b, const Gfx **pc, const Gfx **stack, int *depth) {
    if (*depth + b->frames_n > RSP_DL_DEPTH) return 0;
    for (int i = 0; i < b->tex_n; i++) {
        TexEntry *t = b->tex[i];
        if (!t->used || t->gen != b->tex_gen[i]) {
            geo_stats[9]++;
            return 0;
        }
    }
    uint32_t frame = st->tcache->frame;
    for (int i = 0; i < b->tex_n; i++) b->tex[i]->last_frame = frame;
    ge_nds_dma_wait(); /* the previous block, which may be this one */
    int flush = 0;
    if (b->lit_n && !lights_eq(&b->lights, &st->lights)) {
        geo_stats[7]++;
        /* the lights changed since the color words were made: light and combine the lit vertices again */
        int32_t coeff[RSP_LIGHTS_MAX][3];
        light_prepare(&st->lights, st->model[st->model_top], coeff);
        /* a vertex shared by several triangles is lit once: colors by (normal, alpha, program) */
        static uint32_t ckey[256], ccol[256], cgen[256], gen;
        if (++gen == 0) memset(cgen, 0, sizeof cgen), gen = 1;
        for (int i = 0; i < b->lit_n; i++) {
            const GeoLit *l = &b->lit[i];
            if (l->prog == 0xFF) {
                b->words[l->off] = b->words[l->src];
                continue;
            }
            uint32_t k = l->src ^ (uint32_t)l->prog * 0x9E3779B1u;
            unsigned h = (k * 2654435761u) >> 24;
            if (cgen[h] != gen || ckey[h] != l->src || (ccol[h] >> 16) != l->prog) {
                uint8_t rgb[3];
                light_vertex(&st->lights, coeff, (int8_t)l->src, (int8_t)(l->src >> 8), (int8_t)(l->src >> 16), rgb);
                uint32_t in = (uint32_t)rgb[0] | (uint32_t)rgb[1] << 8 | (uint32_t)rgb[2] << 16 | (l->src & 0xFF000000u);
                uint32_t c = cc_run_word(&b->progs[l->prog], in);
                cgen[h] = gen, ckey[h] = l->src;
                ccol[h] = (uint32_t)l->prog << 16 | (c >> 3 & 0x1F) | (c >> 6 & 0x3E0) | (c >> 9 & 0x7C00);
            }
            b->words[l->off] = ccol[h] & 0xFFFF;
        }
        memcpy(&b->lights, &st->lights, sizeof b->lights);
        flush = 1;
    }
    /* world polygon IDs continue from the frame's counter; the words keep the last replay's: the same start
     * (a frame drawn in the same order) leaves them as they are */
    unsigned id = ge_nds_poly_world_take(b->patch_n);
    if (b->patch_n && id != b->id_base) {
        b->id_base = (uint8_t)id;
        flush = 1;
        uint32_t *words = b->words;
        const uint16_t *patch = b->patch;
        for (int i = 0, n = b->patch_n; i < n; i++) {
            uint32_t *w = &words[patch[i]];
            id = id + 1 < GE_POLY_ID_WORLD ? id + 1 : 0;
            *w = (*w & ~(63u << 24)) | id << 24;
        }
    }
    if (flush) ge_nds_dc_flush(b->words, b->words_n * 4);
    ge_nds_dma_send(b->words, b->words_n);
    /* the state the block left */
    {
        int32_t proj[16];
        RspCounters cnt;
        memcpy(proj, st->proj, sizeof proj);
        memcpy(&cnt, &st->cnt, sizeof cnt);
        int zseen_prev = st->zseen_prev, sky = st->sky_layer, ovl = st->ovl_layer, top = st->sky_top;
        int fog_sent = st->fog_sent;
        uint8_t fog_color[4];
        memcpy(fog_color, st->fog_color, 4);
        int16_t fm = st->fog_fm, fo = st->fog_fo;
        uint8_t in_room = st->in_room, in_sky = st->in_sky, room_seen = st->room_seen, bg_now = st->bg_now,
                bg_prev = st->bg_prev;
        const uint8_t *cap_addr = st->cap_addr;
        uint32_t cap_bytes = st->cap_bytes, cap_rects = st->cap_rects;
        const GeTex *cap_tex = st->cap_tex;
        const uint8_t *portal_addr = st->portal_addr;
        uint16_t pw = st->portal_w, ph = st->portal_h;
        uint8_t prec = st->portal_rec, pdrawn = st->portal_drawn;
        uint8_t geo_on = st->geo_on, obj_on = st->obj_on;
        uint32_t lost0 = st->vtx_lost[0] & ~(uint32_t)b->vtx_mask, lost1 = st->vtx_lost[1] & ~(uint32_t)(b->vtx_mask >> 32);
        RspLights lights;
        memcpy(&lights, &st->lights, sizeof lights);
        int8_t geo_dyn = st->geo_dyn, geo_d0 = st->geo_d0;
        uint32_t geo_static = st->geo_static, stamp = st->shade_stamp;
        uint32_t cimg = st->cimg, zimg = st->zimg;
        int8_t lookat[2][3];
        memcpy(lookat, st->lookat, sizeof lookat);
        /* the vertex slots the block did not load keep theirs */
        memcpy((uint8_t *)st + KEY_START, (const uint8_t *)&b->post + KEY_START, sizeof *st - KEY_START);
        for (int i = 0; i < RSP_VTX_MAX; i++)
            if (b->vtx_mask >> i & 1) st->vtx[i] = b->post.vtx[i];
        /* a stamp not used before: shaded vertices and the combiner are redone */
        st->shade_stamp = stamp + 1 ? stamp + 1 : 1;
        st->cimg = cimg, st->zimg = zimg;
        memcpy(st->lookat, lookat, sizeof lookat);
        memcpy(st->proj, proj, sizeof proj);
        memcpy(&st->cnt, &cnt, sizeof cnt);
        st->zseen_prev = zseen_prev, st->sky_layer = sky, st->ovl_layer = ovl, st->sky_top = top;
        st->fog_sent = fog_sent;
        memcpy(st->fog_color, fog_color, 4);
        st->fog_fm = fm, st->fog_fo = fo;
        st->in_room = in_room, st->in_sky = in_sky, st->room_seen = room_seen, st->bg_now = bg_now;
        st->bg_prev = bg_prev;
        st->cap_addr = cap_addr, st->cap_bytes = cap_bytes, st->cap_rects = cap_rects, st->cap_tex = cap_tex;
        st->portal_addr = portal_addr, st->portal_w = pw, st->portal_h = ph, st->portal_rec = prec;
        st->portal_drawn = pdrawn;
        st->obj_on = obj_on, st->vtx_lost[0] = lost0, st->vtx_lost[1] = lost1;
        st->geo_on = geo_on, st->geo_dyn = geo_dyn, st->geo_d0 = geo_d0;
        memcpy(&st->lights, &lights, sizeof lights);
        st->lights_dirty = 1; /* light_coeff is the recording's */
        st->geo_rec = 0;
        st->geo_resume = b->resume;
        for (int i = 0; i < b->frames_n; i++) geo_static |= 1u << (*depth + 1 + i);
        st->geo_static = geo_static;
    }
    ge_nds_state_set(&b->ge);
    st->cnt.tris += b->tris;
    if (b->fog && !st->fog_sent && st->be->set_fog) {
        GeFog f;
        fog_build(st->fog_fm, st->fog_fo, st->fog_color, st->proj, &f);
        st->be->set_fog(st->be->ctx, &f);
        st->fog_sent = 1;
    }
    for (int i = 0; i < b->frames_n; i++) stack[*depth + i] = b->frames[i];
    *depth += b->frames_n;
    *pc = b->end_pc;
    st->be = &sGuardBe;
    b->uses++;
    geo_stats[0]++, geo_stats[1] += b->tris;
    return 1;
}

/* a start point: returns where the decoder goes on (the block's end when replayed) */
const Gfx *geo_start(RspState *st, const Gfx *pc, const Gfx **stack, int *depth) {
    if (!st->geo_on || st->geo_rec || st->portal_addr || (st->bg_prev && st->in_room) || !st->tcache) return pc;
    if (!(st->geo_static >> *depth & 1)) return pc; /* this list is not static memory */
#ifdef OBJ_CACHE
    if (OBJ_HERE(st)) return obj_start(st, pc, stack, depth);
#endif
    GeoPc *e = pc_find(pc, 1);
    if (!e) return pc;
    uint32_t frame = frame_now();
    if (e->skip_until && (int32_t)(frame - e->skip_until) < 0) return pc;
    if (st->tex_bound == &st->tex_white) return pc;
    uint32_t mask = e->mask_known ? e->mask : 0;
    uint32_t mtb[MW1 - MW0];
    const uint32_t *mt = mask_tmpl(mtb, mask);
    for (GeoBlock *b = e->first; b; b = b->next) {
        if (b->mask != mask || !key_eq(st, mt, b->key)) continue;
        if (b->seg[0] != st->seg[2] || b->seg[1] != st->seg[3] || b->seg[2] != st->seg[4] || b->seg[3] != st->seg[5])
            continue;
        if (replay(st, b, &pc, stack, depth)) {
            e->hits++;
            return pc;
        }
        break; /* a texture moved: record it again */
    }
    /* a start point that keeps changing its entry state: leave it alone for a while */
    int variants = 0;
    for (GeoBlock *b = e->first; b; b = b->next) variants++;
    if (variants >= 4) {
        geo_stats[6]++;
        e->skip_until = frame + 300;
        return pc;
    }
    if (st->be != sReal) guard_off();
    static uint32_t key[KW];
    uint32_t h = canon(st, key, mask);
    rec_begin(st, e, pc, *depth, key, h);
    return pc;
}

/* ---- backends ---- */

static void abort_rect(void *ctx, const GeRect *r) {
    geo_rec_abort();
    sReal->rect(ctx, r);
}
static void abort_proj(void *ctx, const int32_t m[16]) {
    geo_rec_abort();
    sReal->load_projection(ctx, m);
}
static void abort_vp(void *ctx, int x, int y, int w, int h) {
    geo_rec_abort();
    sReal->set_viewport(ctx, x, y, w, h);
}
static void abort_begin(void *ctx) {
    geo_rec_abort();
    sReal->begin_frame(ctx);
}
static void abort_end(void *ctx) {
    geo_rec_abort();
    sReal->end_frame(ctx);
}

#define GUARD(name, args, call) \
    static void g_##name args { \
        guard_off(); \
        sReal->call; \
    }
GUARD(begin_frame, (void *ctx), begin_frame(ctx))
GUARD(end_frame, (void *ctx), end_frame(ctx))
GUARD(set_viewport, (void *ctx, int x, int y, int w, int h), set_viewport(ctx, x, y, w, h))
GUARD(load_projection, (void *ctx, const int32_t m[16]), load_projection(ctx, m))
GUARD(load_modelview, (void *ctx, const int32_t m[16]), load_modelview(ctx, m))
GUARD(set_poly, (void *ctx, int c, int a), set_poly(ctx, c, a))
GUARD(triangle, (void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c), triangle(ctx, a, b, c))
GUARD(bind_texture, (void *ctx, const GeTex *t), bind_texture(ctx, t))
GUARD(rect, (void *ctx, const GeRect *r), rect(ctx, r))
GUARD(set_depth, (void *ctx, int m, int32_t d), set_depth(ctx, m, d))
GUARD(set_poly_equal, (void *ctx, int on), set_poly_equal(ctx, on))
GUARD(set_poly_fog, (void *ctx, int on), set_poly_fog(ctx, on))

void geo_backends_init(void) {
#ifdef OBJ_CACHE
    obj_backend_init();
#endif
    sRecBe = *sReal;
    sRecBe.triangle = ge_nds_rec_triangle;
    sRecBe.rect = abort_rect;
    sRecBe.load_projection = abort_proj;
    sRecBe.set_viewport = abort_vp;
    sRecBe.begin_frame = abort_begin;
    sRecBe.end_frame = abort_end;
    sGuardBe = *sReal;
    sGuardBe.begin_frame = g_begin_frame;
    sGuardBe.end_frame = g_end_frame;
    sGuardBe.set_viewport = g_set_viewport;
    sGuardBe.load_projection = g_load_projection;
    sGuardBe.load_modelview = g_load_modelview;
    sGuardBe.set_poly = g_set_poly;
    sGuardBe.triangle = g_triangle;
    sGuardBe.bind_texture = g_bind_texture;
    sGuardBe.rect = g_rect;
    sGuardBe.set_depth = g_set_depth;
    sGuardBe.set_poly_equal = g_set_poly_equal;
    sGuardBe.set_poly_fog = g_set_poly_fog;
}

#endif
