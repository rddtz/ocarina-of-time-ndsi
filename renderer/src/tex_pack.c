/* RGBA8888 -> DS texture formats. */
#include <string.h>
#include "tex_pack.h"
#include "n64_gbi.h"

int tex_format_for(uint8_t n64_fmt) {
    return (n64_fmt == G_IM_FMT_IA || n64_fmt == G_IM_FMT_I) ? GE_TEX_A5I3 : GE_TEX_RGB5A1;
}

static int log_size(int n) {
    int l = 0;
    while ((8 << l) < n) l++;
    return l;
}

/* 4x4 ordered-dither thresholds: RGB5A1 has 1-bit alpha, partial alpha becomes a pattern */
static const uint8_t kBayer[4][4] = {{8, 136, 40, 168}, {200, 72, 232, 104}, {56, 184, 24, 152}, {248, 120, 216, 88}};

int tex_pack(const uint8_t *rgba, int w, int h, int format, uint8_t *out, uint32_t cap, TexPacked *info) {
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
            const uint8_t *th = kBayer[y & 3];
            for (int x = 0; x < w; x++, s += 4, d += 2) {
                uint16_t c = (uint16_t)((s[0] >> 3) | ((s[1] >> 3) << 5) | ((s[2] >> 3) << 10) | (s[3] >= th[x & 3] ? 0x8000 : 0));
                d[0] = (uint8_t)c;
                d[1] = (uint8_t)(c >> 8);
            }
        } else {
            uint8_t *d = out + (uint32_t)y * pw;
            for (int x = 0; x < w; x++, s += 4) d[x] = (uint8_t)((s[0] >> 5) | (s[3] >> 3) << 3);
        }
    }
    info->format = (uint8_t)format;
    info->log_w = (uint8_t)lw;
    info->log_h = (uint8_t)lh;
    info->bytes = bytes;
    return 0;
}

int tex_pack_indices(const uint8_t *idx, int w, int h, int format, uint8_t *out, uint32_t cap, TexPacked *info) {
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return -1;
    int lw = log_size(w), lh = log_size(h);
    int pw = 8 << lw, ph = 8 << lh;
    uint32_t bytes = format == GE_TEX_PAL16 ? (uint32_t)pw * ph / 2 : (uint32_t)pw * ph;
    if (bytes > cap) return -1;
    memset(out, 0, bytes);
    for (int y = 0; y < h; y++) {
        const uint8_t *s = idx + (uint32_t)y * w;
        if (format == GE_TEX_PAL16) {
            uint8_t *d = out + (uint32_t)y * pw / 2;
            for (int x = 0; x < w; x++) d[x / 2] |= (uint8_t)((s[x] & 15) << ((x & 1) * 4));
        } else {
            memcpy(out + (uint32_t)y * pw, s, (size_t)w);
        }
    }
    info->format = (uint8_t)format;
    info->log_w = (uint8_t)lw;
    info->log_h = (uint8_t)lh;
    info->bytes = bytes;
    return 0;
}
