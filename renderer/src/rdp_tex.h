#ifndef RDP_TEX_H
#define RDP_TEX_H

#include <stdint.h>
#include "tex_decode.h"

typedef struct {
    uint8_t fmt, siz, palette, cms, cmt, masks, maskt, shifts, shiftt;
    uint16_t line_bytes, tmem, uls, ult, lrs, lrt;
} RdpTile;

typedef struct {
    const uint8_t *addr;
    uint32_t size_bytes;
    uint16_t line_bytes; /* 0: LOADBLOCK, use the tile's line; else LOADTILE source stride */
} RdpLoaded;

typedef struct {
    const uint8_t *img;
    uint8_t img_siz;
    uint16_t img_width;
    RdpTile tile[8];
    RdpLoaded loaded[2]; /* slot = tile.tmem != 0, as gfx_pc.c */
    uint16_t tlut[256];  /* host order */
    uint32_t tlut_gen;   /* bumps on every LOADTLUT */
} RdpTex;

void rdp_set_timg(RdpTex *t, uint32_t w0, const void *addr);
void rdp_set_tile(RdpTex *t, uint32_t w0, uint32_t w1);
void rdp_set_tile_size(RdpTex *t, uint32_t w0, uint32_t w1);
void rdp_load_block(RdpTex *t, uint32_t w0, uint32_t w1);
void rdp_load_tile(RdpTex *t, uint32_t w0, uint32_t w1);
void rdp_load_tlut(RdpTex *t, uint32_t w0, uint32_t w1);

/* Texture the given tile samples. 0 ok, -1 nothing loaded or too big. */
int rdp_tex_desc(const RdpTex *t, int tile, TexDesc *out);

#endif
