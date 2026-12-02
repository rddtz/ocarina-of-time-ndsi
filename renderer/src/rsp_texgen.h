#ifndef RSP_TEXGEN_H
#define RSP_TEXGEN_H

#include "rsp_decode.h"

/* G_TEXTURE_GEN texture coordinates of n freshly loaded (lit) vertices */
void rsp_texgen(RspState *st, RspVtx *d, uint32_t n);

#endif
