/* RDP texture state: image pointer, tile descriptors, loads and TLUT.
 * TMEM is not emulated byte by byte: like gfx_pc.c, a load remembers where
 * the texels live in RAM, in one of two slots (tmem == 0 or not). */
#include "rdp_tex.h"
#include "n64_gbi.h"

#define F(w, sh, n) (((w) >> (sh)) & ((1u << (n)) - 1))

static int siz_shift(uint8_t siz) {
    return siz == G_IM_SIZ_32b ? 2 : siz == G_IM_SIZ_16b ? 1 : 0;
}

void rdp_set_timg(RdpTex *t, uint32_t w0, const void *addr) {
    t->img = addr;
    t->img_siz = (uint8_t)F(w0, 19, 2);
    t->img_width = (uint16_t)(F(w0, 0, 12) + 1);
}

void rdp_set_tile(RdpTex *t, uint32_t w0, uint32_t w1) {
    RdpTile *d = &t->tile[F(w1, 24, 3)];
    d->fmt = (uint8_t)F(w0, 21, 3);
    d->siz = (uint8_t)F(w0, 19, 2);
    d->line_bytes = (uint16_t)(F(w0, 9, 9) * 8);
    d->tmem = (uint16_t)F(w0, 0, 9);
    d->palette = (uint8_t)F(w1, 20, 4);
    d->cmt = (uint8_t)F(w1, 18, 2);
    d->maskt = (uint8_t)F(w1, 14, 4);
    d->shiftt = (uint8_t)F(w1, 10, 4);
    d->cms = (uint8_t)F(w1, 8, 2);
    d->masks = (uint8_t)F(w1, 4, 4);
    d->shifts = (uint8_t)F(w1, 0, 4);
    /* RDP: without a mask a coordinate clamps (gfx_dp_set_tile) */
    if (!d->masks) d->cms |= G_TX_CLAMP;
    if (!d->maskt) d->cmt |= G_TX_CLAMP;
}

void rdp_set_tile_size(RdpTex *t, uint32_t w0, uint32_t w1) {
    RdpTile *d = &t->tile[F(w1, 24, 3)];
    d->uls = (uint16_t)F(w0, 12, 12);
    d->ult = (uint16_t)F(w0, 0, 12);
    d->lrs = (uint16_t)F(w1, 12, 12);
    d->lrt = (uint16_t)F(w1, 0, 12);
}

void rdp_load_block(RdpTex *t, uint32_t w0, uint32_t w1) {
    (void)w0; /* uls/ult are always 0 for blocks */
    RdpLoaded *l = &t->loaded[t->tile[F(w1, 24, 3)].tmem != 0];
    l->addr = t->img;
    l->size_bytes = (F(w1, 12, 12) + 1) << siz_shift(t->img_siz);
    l->line_bytes = 0;
}

void rdp_load_tile(RdpTex *t, uint32_t w0, uint32_t w1) {
    RdpLoaded *l = &t->loaded[t->tile[F(w1, 24, 3)].tmem != 0];
    uint32_t uls = F(w0, 12, 12) >> G_TEXTURE_IMAGE_FRAC, ult = F(w0, 0, 12) >> G_TEXTURE_IMAGE_FRAC;
    uint32_t lrs = F(w1, 12, 12) >> G_TEXTURE_IMAGE_FRAC, lrt = F(w1, 0, 12) >> G_TEXTURE_IMAGE_FRAC;
    int sh = siz_shift(t->img_siz);
    uint32_t full_line = (uint32_t)t->img_width << sh;
    l->addr = t->img ? t->img + full_line * ult + (uls << sh) : 0;
    l->size_bytes = ((lrs - uls + 1) << sh) * (lrt - ult + 1);
    l->line_bytes = (uint16_t)full_line;
}

void rdp_load_tlut(RdpTex *t, uint32_t w0, uint32_t w1) {
    (void)w0;
    const RdpTile *d = &t->tile[F(w1, 24, 3)];
    uint32_t dest = d->tmem >= 256 ? d->tmem - 256u : 0;
    uint32_t count = F(w1, 14, 10) + 1;
    const uint8_t *s = t->img;
    if (!s) return;
    if (dest + count > 256) count = 256 - dest;
    if (tex_swap64 && !((uintptr_t)s & 1)) {
        /* N64 halfword i (bytes 2i, 2i+1 at address ^ 7) is the little-endian halfword at (s + 2i) ^ 6 */
        for (uint32_t i = 0; i < count; i++) t->tlut[dest + i] = *(const uint16_t *)((uintptr_t)(s + i * 2) ^ 6u);
    } else {
        for (uint32_t i = 0; i < count; i++) t->tlut[dest + i] = (uint16_t)((tex_byte(s + i * 2) << 8) | tex_byte(s + i * 2 + 1));
    }
    if (++t->tlut_gen == 0) t->tlut_gen = 1;
}

int rdp_tex_desc(const RdpTex *t, int tile, TexDesc *out) {
    const RdpTile *d = &t->tile[tile & 7];
    const RdpLoaded *l = &t->loaded[d->tmem != 0];
    if (!l->addr) return -1;
    uint32_t w = ((uint32_t)(d->lrs - d->uls) >> 2) + 1;
    uint32_t h = ((uint32_t)(d->lrt - d->ult) >> 2) + 1;
    if (d->lrs < d->uls) w = 1;
    if (d->lrt < d->ult) h = 1;
    /* a masked axis repeats every 1 << mask texels: that is the image the DS must hold */
    if (d->masks && (1u << d->masks) < w) w = 1u << d->masks;
    if (d->maskt && (1u << d->maskt) < h) h = 1u << d->maskt;
    if (w * h > TEX_DECODE_MAX_TEXELS) return -1;

    out->addr = l->addr;
    out->fmt = d->fmt;
    out->siz = d->siz;
    out->width = (uint16_t)w;
    out->height = (uint16_t)h;
    out->line_bytes = l->line_bytes ? l->line_bytes : d->line_bytes;
    /* 32b texels are split over the two TMEM halves: a 32b tile line counts 2 bytes per texel */
    if (!l->line_bytes && d->siz == G_IM_SIZ_32b) out->line_bytes *= 2;
    if (!out->line_bytes) out->line_bytes = (uint16_t)((w << siz_shift(d->siz)) >> (d->siz == G_IM_SIZ_4b));
    out->tlut = d->fmt != G_IM_FMT_CI ? 0 : d->siz == G_IM_SIZ_4b ? &t->tlut[(d->palette & 15) * 16] : t->tlut;
    out->tlut_gen = t->tlut_gen;
    out->cms = d->cms;
    out->cmt = d->cmt;
    out->masks = d->masks;
    out->maskt = d->maskt;
    return 0;
}
