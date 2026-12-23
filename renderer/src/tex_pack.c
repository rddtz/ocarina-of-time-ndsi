/* RGBA8888 -> DS texture formats. */
#include <string.h>
#include "tex_pack.h"
#include "tex_decode.h"
#include "n64_gbi.h"

int tex_format_for(uint8_t n64_fmt) {
    return (n64_fmt == G_IM_FMT_IA || n64_fmt == G_IM_FMT_I) ? GE_TEX_A5I3 : GE_TEX_RGB5A1;
}

static int log_size(int n) {
    int l = 0;
    while ((8 << l) < n) l++;
    return l;
}

/* Fill the power-of-two padding by repeating the last column and row: the N64 clamps at the tile's edge
 * (G_TX_CLAMP, or no mask), the DS at the padded size, so stretched UI pieces (magic meter middle, window
 * borders) would otherwise sample transparent padding. bits: 4, 8 or 16 per texel. */
static void pad_edges(uint8_t *out, int w, int h, int pw, int ph, int bits) {
    int row = pw * bits / 8;
    for (int y = 0; y < h; y++) {
        uint8_t *r = out + (uint32_t)y * row;
        for (int x = w; x < pw; x++) {
            if (bits == 16) r[x * 2] = r[(w - 1) * 2], r[x * 2 + 1] = r[(w - 1) * 2 + 1];
            else if (bits == 8) r[x] = r[w - 1];
            else {
                int v = (r[(w - 1) / 2] >> (((w - 1) & 1) * 4)) & 15;
                r[x / 2] = (uint8_t)((r[x / 2] & ~(15 << ((x & 1) * 4))) | v << ((x & 1) * 4));
            }
        }
    }
    for (int y = h; y < ph; y++) memcpy(out + (uint32_t)y * row, out + (uint32_t)(h - 1) * row, (size_t)row);
}

TEX_HOT int tex_pack(const uint8_t *rgba, int w, int h, int format, uint8_t *out, uint32_t cap, TexPacked *info) {
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return -1;
    int lw = log_size(w), lh = log_size(h);
    int pw = 8 << lw, ph = 8 << lh;
    uint32_t bpp = format == GE_TEX_RGB5A1 ? 2 : 1;
    uint32_t bytes = (uint32_t)pw * ph * bpp;
    if (bytes > cap) return -1;

    memset(out, 0, bytes);
    for (int y = 0; y < h; y++) {
        const uint8_t *s = rgba + (uint32_t)y * w * 4;
        if (format == GE_TEX_RGB5A1) {
            uint8_t *d = out + (uint32_t)y * pw * 2;
            for (int x = 0; x < w; x++, s += 4, d += 2) {
                uint16_t c = (uint16_t)((s[0] >> 3) | ((s[1] >> 3) << 5) | ((s[2] >> 3) << 10) | (s[3] >= 128 ? 0x8000 : 0));
                d[0] = (uint8_t)c;
                d[1] = (uint8_t)(c >> 8);
            }
        } else {
            uint8_t *d = out + (uint32_t)y * pw;
            for (int x = 0; x < w; x++, s += 4) d[x] = (uint8_t)((s[0] >> 5) | (s[3] >> 3) << 3);
        }
    }
    pad_edges(out, w, h, pw, ph, (int)bpp * 8);
    info->format = (uint8_t)format;
    info->log_w = (uint8_t)lw;
    info->log_h = (uint8_t)lh;
    info->bytes = bytes;
    return 0;
}

/* DS 16-bit texels (tex_decode_rgb5a1) */
int tex_pack_rgb5a1(const uint16_t *px, int w, int h, uint8_t *out, uint32_t cap, TexPacked *info) {
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return -1;
    int lw = log_size(w), lh = log_size(h);
    int pw = 8 << lw, ph = 8 << lh;
    uint32_t bytes = (uint32_t)pw * ph * 2;
    if (bytes > cap) return -1;
    if (w == pw) memcpy(out, px, (size_t)w * h * 2);
    else
        for (int y = 0; y < h; y++) memcpy(out + (uint32_t)y * pw * 2, px + (uint32_t)y * w, (size_t)w * 2);
    pad_edges(out, w, h, pw, ph, 16);
    info->format = GE_TEX_RGB5A1;
    info->log_w = (uint8_t)lw;
    info->log_h = (uint8_t)lh;
    info->bytes = bytes;
    return 0;
}

TEX_HOT int tex_pack_indices(const uint8_t *idx, int w, int h, int format, uint8_t *out, uint32_t cap, TexPacked *info) {
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return -1;
    int lw = log_size(w), lh = log_size(h);
    int pw = 8 << lw, ph = 8 << lh;
    uint32_t bytes = format == GE_TEX_PAL16 ? (uint32_t)pw * ph / 2 : (uint32_t)pw * ph;
    if (bytes > cap) return -1;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = idx + (uint32_t)y * w;
        if (format == GE_TEX_PAL16) {
            uint8_t *d = out + (uint32_t)y * pw / 2;
            int x = 0;
            for (; x + 1 < w; x += 2) *d++ = (uint8_t)((s[x] & 15) | s[x + 1] << 4);
            if (x < w) *d = s[x] & 15; /* its other half: pad_edges */
        } else {
            memcpy(out + (uint32_t)y * pw, s, (size_t)w);
        }
    }
    pad_edges(out, w, h, pw, ph, format == GE_TEX_PAL16 ? 4 : 8);
    info->format = (uint8_t)format;
    info->log_w = (uint8_t)lw;
    info->log_h = (uint8_t)lh;
    info->bytes = bytes;
    return 0;
}
