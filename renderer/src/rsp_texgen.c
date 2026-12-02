/* G_TEXTURE_GEN: environment-mapped texture coordinates (sword blades, rupees, bottles, metal and crystal),
 * computed from the vertex normal and the game's LookAt, as gfx_pc.c vtx_shade does (3DS port, checked against
 * the N64 in ares with tools/statediff): s = (n . lookat_x + 1) / 4, t = (n . lookat_y + 1) / 4, both in
 * texture-scale units (G_TEXTURE), or with G_TEXTURE_GEN_LINEAR acos(-dot) / (2 pi) over the same 0..1/2.
 * The coordinates are stored as N64 texture coordinates scaled by 1 / 65536, so shade_vtx's tex_coord applies
 * the G_TEXTURE scale and the tile like any other vertex. Only texgen loads come here: main RAM. */
#include <string.h>
#include "rsp_decode.h"
#include "rsp_light.h"
#include "rsp_texgen.h"

/* acos(-x) / (2 pi) * 65536 for x = -1 + i / 64, i = 0..128 */
static const uint16_t sAcos[129] = {
    0, 1846, 2614, 3206, 3707, 4150, 4553, 4924, 5271, 5599, 5909, 6207, 6492, 6766, 7031, 7289, 7538, 7782, 8019, 8251,
    8477, 8700, 8918, 9132, 9342, 9549, 9753, 9954, 10153, 10349, 10542, 10733, 10923, 11110, 11295, 11479, 11661,
    11841, 12020, 12198, 12375, 12550, 12724, 12897, 13069, 13240, 13410, 13580, 13748, 13916, 14084, 14250, 14417,
    14582, 14748, 14912, 15077, 15241, 15405, 15568, 15732, 15895, 16058, 16221, 16384, 16547, 16710, 16873, 17036,
    17200, 17363, 17527, 17691, 17856, 18020, 18186, 18351, 18518, 18684, 18852, 19020, 19188, 19358, 19528, 19699,
    19871, 20044, 20218, 20393, 20570, 20748, 20927, 21107, 21289, 21473, 21658, 21845, 22035, 22226, 22419, 22615,
    22814, 23015, 23219, 23426, 23636, 23850, 24068, 24291, 24517, 24749, 24986, 25230, 25479, 25737, 26002, 26276,
    26561, 26859, 27169, 27497, 27844, 28215, 28618, 29061, 29562, 30154, 30922, 32767
};

static int32_t lin(int32_t d) { /* d: Q12 dot, -4096..4096 */
    uint32_t u = (uint32_t)(d + 4096) * 64; /* 0 .. 128 << 12 */
    uint32_t i = u >> 12, f = u & 4095;
    if (i >= 128) return sAcos[128];
    return (int32_t)(sAcos[i] + (((int32_t)sAcos[i + 1] - (int32_t)sAcos[i]) * (int32_t)f >> 12));
}

void rsp_texgen(RspState *st, RspVtx *d, uint32_t n) {
#ifdef RSP_NO_TEXGEN
    return;
#endif
    /* no LookAt from the game yet: a fixed +x / +y (gfx_pc.c lookat_def) */
    static const int8_t def[2][3] = {{127, 0, 0}, {0, 127, 0}};
    static int32_t sMv[16], sCoeff[RSP_LIGHTS_MAX][3];
    static int8_t sDir[2][3];
    static uint8_t sValid;
    const int32_t *mv = st->model[st->model_top];
    int8_t dir[2][3];
    for (int k = 0; k < 2; k++) {
        const int8_t *s = st->lookat[k][0] | st->lookat[k][1] | st->lookat[k][2] ? st->lookat[k] : def[k];
        dir[k][0] = s[0], dir[k][1] = s[1], dir[k][2] = s[2];
    }
    if (!sValid || memcmp(sMv, mv, sizeof sMv) || memcmp(sDir, dir, sizeof sDir)) {
        RspLights l;
        memset(&l, 0, sizeof l);
        l.count = 2;
        for (int k = 0; k < 2; k++)
            for (int j = 0; j < 3; j++) l.slot[k].dir[j] = dir[k][j];
        light_prepare(&l, mv, sCoeff);
        memcpy(sMv, mv, sizeof sMv), memcpy(sDir, dir, sizeof sDir), sValid = 1;
    }
    int linear = (st->geometry_mode & G_TEXTURE_GEN_LINEAR) != 0;
    for (uint32_t i = 0; i < n; i++, d++) {
        int32_t out[2];
        for (int k = 0; k < 2; k++) {
            const int32_t *c = sCoeff[k];
            int32_t v = ((d->nx * c[0] + d->ny * c[1] + d->nz * c[2]) * 516) >> 16; /* Q12, as light_vertex */
            v = v < -4096 ? -4096 : v > 4096 ? 4096 : v;
            v = linear ? lin(v) : (v + 4096) * 4;
            out[k] = v > 32767 ? 32767 : v;
        }
        d->v.s = (int16_t)out[0], d->v.t = (int16_t)out[1];
    }
}
