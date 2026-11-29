/* gfx_pc.h-shaped entry points over the decoder and the GE backend. */
#include "gfx_nds.h"
#include "rsp_decode.h"
#include "ge_nds.h"

static RspState sRsp;
static unsigned sTris;

void gfx_init(void) {
    rsp_init(&sRsp, ge_nds_backend(), rsp_resolve_simple);
}

void gfx_start_frame(void) {
    sRsp.be->begin_frame(sRsp.be->ctx);
}

void gfx_run(union Gfx *commands) {
    uint32_t before = sRsp.cnt.tris;
    rsp_run(&sRsp, commands);
    sTris = sRsp.cnt.tris - before;
}

void gfx_end_frame(void) {
    sRsp.be->end_frame(sRsp.be->ctx);
}

unsigned gfx_tri_count(void) {
    return sTris;
}

unsigned gfx_error_count(void) {
    return sRsp.cnt.bad_addr + sRsp.cnt.tris_oob + sRsp.cnt.unknown_ops;
}
