/* Decoder setup, run once: out of ITCM (rsp_decode.c is there and full). */
#include <string.h>
#include "rsp_decode.h"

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
