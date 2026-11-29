/*
 * F3DEX2 display-list decoder. Keeps the RSP state the game relies on and
 * hands final triangles to a GeBackend. No libnds and no float here.
 */
#include <string.h>
#include "rsp_decode.h"
#include "mtx_convert.h"

#define OPCODE(w0) ((uint8_t)((w0) >> 24))

void *rsp_resolve_simple(uint32_t w1, const uintptr_t seg[16]) {
    uintptr_t base = seg[(w1 >> 24) & 0xF];
    if (base == 0) return NULL;
    return (void *)(base + (w1 & 0x00FFFFFFu));
}

void rsp_init(RspState *st, const GeBackend *be, RspResolve resolve) {
    memset(st, 0, sizeof(*st));
    st->be = be;
    st->resolve = resolve;
    for (int i = 0; i < 16; i++) st->proj[i] = st->model[0][i] = (i % 5 == 0) ? 4096 : 0;
    st->model_dirty = 1;
    st->cull_sent = -1;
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
    for (uint32_t i = 0; i < n; i++) {
        const Vtx_t *s = &src[i].v;
        RspVtx *d = &st->vtx[end - n + i];
        d->v.x = s->ob[0];
        d->v.y = s->ob[1];
        d->v.z = s->ob[2];
        d->v.s = s->tc[0];
        d->v.t = s->tc[1];
        d->v.r = s->cn[0];
        d->v.g = s->cn[1];
        d->v.b = s->cn[2];
        d->v.a = s->cn[3];
        d->nx = (int8_t)s->cn[0];
        d->ny = (int8_t)s->cn[1];
        d->nz = (int8_t)s->cn[2];
    }
}

static void draw_tri(RspState *st, uint32_t a, uint32_t b, uint32_t c) {
    a >>= 1, b >>= 1, c >>= 1; /* F3DEX2 indices are stored doubled */
    if (a >= RSP_VTX_MAX || b >= RSP_VTX_MAX || c >= RSP_VTX_MAX) {
        st->cnt.tris_oob++;
        return;
    }
    st->cnt.tris++;
    st->be->triangle(st->be->ctx, &st->vtx[a].v, &st->vtx[b].v, &st->vtx[c].v);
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
        default:
            break;
    }
}

/* Opcodes that are valid but need no work at this stage. */
static int ignored(uint8_t op) {
    switch (op) {
        case G_NOOP:
        case G_SPNOOP:
        case G_CULLDL:
        case G_BRANCH_Z:
        case G_RDPHALF_1:
        case G_RDPHALF_2:
        case G_SETOTHERMODE_L:
        case G_SETOTHERMODE_H:
        case G_TEXTURE:
        case G_MTX:
        case G_POPMTX:
        case G_GEOMETRYMODE:
        case G_MOVEMEM:
            return 1;
        default:
            return op >= 0xE4; /* RDP commands (M1b) */
    }
}

int rsp_run(RspState *st, const Gfx *dl) {
    const Gfx *stack[RSP_DL_DEPTH];
    int depth = 0;
    const Gfx *pc = dl;

    for (;;) {
        uint32_t w0 = pc->words.w0, w1 = pc->words.w1;
        uint8_t op = OPCODE(w0);
        pc++;
        switch (op) {
            case G_VTX:
                load_vertices(st, w0, w1);
                break;
            case G_TRI1:
                tri_word(st, w0);
                break;
            case G_TRI2:
            case G_QUAD:
                tri_word(st, w0);
                tri_word(st, w1);
                break;
            case G_MOVEWORD:
                moveword(st, w0, w1);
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
            case G_ENDDL:
                if (depth == 0) return RSP_OK;
                pc = stack[--depth];
                break;
            default:
                if (!ignored(op)) unknown(st, op);
                break;
        }
    }
}
