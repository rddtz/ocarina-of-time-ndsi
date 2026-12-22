/* gfx_pc.h-shaped entry points over the decoder and the GE backend. */
#include "gfx_nds.h"
#include "rsp_decode.h"
#include "tex_cache.h"
#include "tex_decode.h"
#include "ge_nds.h"
#include <string.h>
#include <stdalign.h>
#include <nds.h>
#include "tex_pack.h"
#include "tex_quant.h"
#include "geo_cache.h"

static RspState sRsp __attribute__((section(".sbss")));
static TexCache sTex;
static unsigned sTris;

/* VBlank worker: a thread above the game's priority that wakes at each VBlank and, after a frame was flushed,
 * does that VBlank's work (fog, texture uploads, capture: ge_nds_vblank_work). The game thread used to wait for
 * the VBlank itself, idle for half a retrace per frame on average. IRQ handlers cannot do it: calico runs them on
 * a 64-byte IRQ stack. */
extern volatile int ge_nds_vblank_pending;
extern int ge_nds_vblank_worker;
int ge_nds_vblank_work(void); /* 1: done, 0: again at the next VBlank */
int ge_nds_frame_sent(void);

extern void dsi_diag_vblank(void) __attribute__((weak)); /* hardware test builds (DSI_DIAG, dsi_platform.c) */

static int vblank_entry(void *arg) {
    (void)arg;
    for (;;) {
        swiWaitForVBlank();
        if (dsi_diag_vblank) dsi_diag_vblank();
        /* only once the GE has the whole frame (its swap is this VBlank); while the DMA still feeds it, the
         * old frame stays on screen another retrace */
        if (ge_nds_vblank_pending && ge_nds_frame_sent()) {
            if (ge_nds_vblank_work()) ge_nds_vblank_pending = 0;
        }
    }
    return 0;
}

static void vblank_worker_start(void) {
    alignas(8) static uint8_t stack[4096];
    static Thread thread;
    threadPrepare(&thread, vblank_entry, NULL, &stack[sizeof stack], MAIN_THREAD_PRIO - 4);
    threadAttachLocalStorage(&thread, NULL);
    threadStart(&thread);
    ge_nds_vblank_worker = 1;
}

void gfx_init(void) {
    tex_swap64 = 1; /* game assets: C u64 arrays in ARM byte order */
    ge_nds_init();
    rsp_init(&sRsp, ge_nds_backend(), rsp_resolve_dsi);
    tex_cache_init(&sTex, ge_nds_backend());
    sTex.vram_bytes = (uint32_t)ge_nds_vram_banks * 128u * 1024u;
    rsp_set_tex_cache(&sRsp, &sTex);
#ifdef GEO_CACHE
    geo_init(&sRsp);
    geo_backends_init();
#endif
    vblank_worker_start();
}

/* Framebuffer capture for the game's PreRender (pause background). The DS captures the 3D output of the
 * requesting frame into bank D (ge_nds_capture_arm), textures keeping out of it for that frame and the next.
 * The image is then reduced to a 256-color 256x192 texture (48K of VRAM instead of the 128K bank) and the
 * game's copy-back rects sample it (rsp_decode.c draw_cap_rect). */
static const void *sCapReq;
static uint32_t sCapReqBytes;
static int sCapState; /* 0 none, 1 capturing, 2 image ready */
static int sCapIdle;  /* frames since one drew the capture */
static uint8_t sCapIdx[256 * 192] __attribute__((aligned(4)));
static uint16_t sCapPal[256] __attribute__((aligned(4)));

void gfx_capture_request(const void *dst, unsigned bytes) {
    sCapReq = dst;
    sCapReqBytes = bytes;
}

/* a capture runs over the requesting frame and the next one (capture_frame): neither may be skipped, as the
 * 3DS port never skips a frame the game reads back (3ds_main.c, Port3ds_InterpBlocked) */
int gfx_skip_blocked(void) {
    return sCapReq != 0 || sCapState == 1;
}

static void capture_frame(void) {
    uint32_t full = (uint32_t)ge_nds_vram_banks * 128u * 1024u;
    if (sCapReq) {
        sRsp.cap_addr = sCapReq;
        sRsp.cap_bytes = sCapReqBytes;
        sRsp.cap_tex = 0;
        sCapReq = 0;
        sCapIdle = 0;
        sCapState = 0;
        if (full > GE_NDS_CAP_VRAM_OFF) {
            tex_cache_set_limit(&sTex, GE_NDS_CAP_VRAM_OFF);
            ge_nds_capture_arm();
            sCapState = 1;
        }
    } else if (sCapState == 1) {
        const uint16_t *px = ge_nds_capture_pixels();
        if (px) {
            DSI_STAGE(21);
            tex_quant_bgr555_pal256(px, 256 * 192, sCapIdx, sCapPal);
            DSI_STAGE(22);
            ge_nds_capture_release();
            tex_cache_set_limit(&sTex, full);
            sCapState = 2;
        }
    }
    if (sCapState == 2) {
        /* kept in the cache while drawn; uploaded again if it was evicted */
        TexKey k;
        memset(&k, 0, sizeof k);
        k.addr = sCapIdx;
        k.w = 256, k.h = 192;
        k.fmt = 0xF0; /* not an N64 format */
        const GeTex *t = tex_cache_find(&sTex, &k);
        if (!t) {
            TexPacked p = {.format = GE_TEX_PAL256, .log_w = 5, .log_h = 5, .bytes = sizeof sCapIdx};
            t = tex_cache_put(&sTex, &k, sCapIdx, &p, sCapPal, sizeof sCapPal, 0);
        }
        sRsp.cap_tex = t;
    }
    if (sRsp.cap_addr && sCapState != 1) {
        /* released when the game stops drawing it */
        sCapIdle = sRsp.cap_rects ? 0 : sCapIdle + 1;
        if (sCapIdle > 2) {
            sRsp.cap_addr = 0;
            sRsp.cap_tex = 0;
            sCapState = 0;
        }
    }
    sRsp.cap_rects = 0;
}

/* A frame had more polygons than the GE holds: surfaces that mix two textures are drawn once instead of twice until
 * another scene is loaded (NDS_EXTRA=-DTWO_PASS_ALWAYS: never). The blocks made the other way are dropped. */
static void one_pass_set(int on) {
    ge_nds_ram_full = 0;
    if (sRsp.one_pass == on) return;
    sRsp.one_pass = (uint8_t)on;
#ifdef GEO_CACHE
    geo_invalidate_range(0, ~0u);
#endif
}

void gfx_start_frame(void) {
    while (ge_nds_vblank_pending) swiWaitForVBlank(); /* the last frame's VBlank work comes first */
    capture_frame();
#ifndef TWO_PASS_ALWAYS
    if (ge_nds_ram_full) one_pass_set(1);
#endif
    /* cache entries may have been reused since the last frame */
    sRsp.tex_bound_valid = 0;
    sRsp.tex_dirty = 1;
    sRsp.be->begin_frame(sRsp.be->ctx);
}

void gfx_run(union Gfx *commands) {
    uint32_t before = sRsp.cnt.tris;
    rsp_run(&sRsp, commands);
    sTris = sRsp.cnt.tris - before;
}

void gfx_end_frame(void) {
    sRsp.be->end_frame(sRsp.be->ctx); /* flush, VBlank, texture copy */
    tex_cache_begin_frame(&sTex);
}

unsigned gfx_tri_count(void) {
    return sTris;
}

unsigned gfx_error_count(void) {
    return sRsp.cnt.bad_addr + sRsp.cnt.tris_oob + sRsp.cnt.unknown_ops;
}

/* debug: out = bad_addr, tris_oob, unknown_ops, first unknown opcode (0x100 = none), entry fails, palette fails */
void gfx_dbg_detail(unsigned out[6]) {
    out[0] = sRsp.cnt.bad_addr, out[1] = sRsp.cnt.tris_oob, out[2] = sRsp.cnt.unknown_ops, out[3] = 0x100;
    for (int i = 0; i < 256; i++)
        if (sRsp.cnt.unknown_seen[i >> 3] & (1u << (i & 7))) { out[3] = (unsigned)i; break; }
    out[4] = sTex.stats.fail_entry, out[5] = sTex.stats.fail_pal;
}

void gfx_tex_fail_detail(unsigned *decode, unsigned *pack, unsigned *vram) {
    *decode = sTex.stats.fail_decode;
    *pack = sTex.stats.fail_pack;
    *vram = sTex.stats.fail_vram;
}

void gfx_tex_stats(unsigned *hits, unsigned *misses, unsigned *fails) {
    *hits = sTex.stats.hits;
    *misses = sTex.stats.misses;
    *fails = sTex.stats.fails + (unsigned)ge_nds_queue_dropped();
}

/* cycles per category since the last call (rsp_decode.h PROF_*), then reset */
void gfx_prof_take(unsigned out[7]) {
    for (int i = 0; i < PROF_N && i < 7; i++) {
        out[i] = sRsp.cnt.prof[i];
        sRsp.cnt.prof[i] = 0;
    }
}

/* the same and the vertices loaded, without the reset */
void gfx_prof_peek(unsigned out[8]) {
    for (int i = 0; i < PROF_N && i < 7; i++) out[i] = sRsp.cnt.prof[i];
    out[7] = sRsp.cnt.vtx_loaded;
}

void gfx_counts_take(unsigned out[3]) {
    out[0] = sRsp.cnt.shades, out[1] = sRsp.cnt.vtx_loaded, out[2] = sRsp.cnt.prog_compiles;
    sRsp.cnt.shades = sRsp.cnt.vtx_loaded = sRsp.cnt.prog_compiles = 0;
}

/* the game rewrote memory that may hold textures (DMA into reused buffers: font glyphs, labels) */
void gfx_nds_invalidate_range(const void *start, uint32_t size) {
    if (sRsp.one_pass && sRsp.seg[2] - (uintptr_t)start < size) one_pass_set(0); /* a new scene file */
    tex_cache_invalidate_range(&sTex, start, size);
    rdp_tlut_invalidate_range(start, size);
#ifdef GEO_CACHE
    geo_invalidate_range(start, size);
#endif
}

/* the per-frame graphics pool: palettes built there change at the same address */
void gfx_nds_set_volatile_range(const void *start, unsigned size) {
    rdp_tlut_set_volatile_range(start, size);
}
