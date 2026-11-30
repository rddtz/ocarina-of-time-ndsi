/* gfx_pc.h-shaped entry points over the decoder and the GE backend. */
#include "gfx_nds.h"
#include "rsp_decode.h"
#include "tex_cache.h"
#include "tex_decode.h"
#include "ge_nds.h"

static RspState sRsp __attribute__((section(".sbss")));
static TexCache sTex;
static unsigned sTris;

void gfx_init(void) {
    tex_swap64 = 1; /* game assets: C u64 arrays in ARM byte order */
    ge_nds_init();
    rsp_init(&sRsp, ge_nds_backend(), rsp_resolve_dsi);
    tex_cache_init(&sTex, ge_nds_backend());
    sTex.vram_bytes = (uint32_t)ge_nds_vram_banks * 128u * 1024u;
    rsp_set_tex_cache(&sRsp, &sTex);
}

void gfx_start_frame(void) {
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

void gfx_counts_take(unsigned out[3]) {
    out[0] = sRsp.cnt.shades, out[1] = sRsp.cnt.vtx_loaded, out[2] = sRsp.cnt.prog_compiles;
    sRsp.cnt.shades = sRsp.cnt.vtx_loaded = sRsp.cnt.prog_compiles = 0;
}
