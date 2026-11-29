#ifndef RSP_DECODE_H
#define RSP_DECODE_H

#include <stdint.h>
#include "n64_gbi.h"
#include "ge_backend.h"

#define RSP_VTX_MAX 64
#define RSP_DL_DEPTH 10
#define RSP_MTX_DEPTH 10
#define RSP_LIGHTS_MAX 7

#define RSP_MAX_COMMANDS (1u << 20) /* per rsp_run; guards malformed lists */

enum { RSP_OK = 0, RSP_ERR_DEPTH, RSP_ERR_LOOP };

/* Maps a display-list address word to a pointer; NULL if unresolvable. */
typedef void *(*RspResolve)(uint32_t w1, const uintptr_t seg[16]);

typedef struct {
    uint32_t tris, tris_oob, mtx_pop_empty, unknown_ops, bad_addr;
    uint8_t unknown_seen[32]; /* bitmap of unknown opcodes, one warning each */
} RspCounters;

typedef struct {
    GeVtx v;
    int8_t nx, ny, nz; /* normal, valid when lighting was on at load time */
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
    int cull_sent;
    RspLights lights;
    int32_t light_coeff[RSP_LIGHTS_MAX][3]; /* Q12 light dirs in model space */
    int lights_dirty;
    RspCounters cnt;
} RspState;

void rsp_init(RspState *st, const GeBackend *be, RspResolve resolve);
int rsp_run(RspState *st, const Gfx *dl);
void *rsp_resolve_simple(uint32_t w1, const uintptr_t seg[16]);

#endif
