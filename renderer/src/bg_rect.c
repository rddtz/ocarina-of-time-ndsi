/* S2DEX background rectangles: the pre-rendered room pictures (Market entrance, back alley, Temple of Time
 * outside, shops). The N64 copies a 320x240 image to the screen (game/port/src/gfx/gfx_pc.c draws it as
 * texture rectangles in 16-row strips). Here the image is reduced once to DS pixels (box filter, 5 -> 4 on
 * each axis), kept in RAM and drawn as three 256x64 RGB5A1 textures (96 KB of VRAM, uploaded from RAM when
 * the picture changes or its VRAM was taken back). A sampled fingerprint finds a new picture at the same
 * address (another room, or a JPEG decoded in place). */
#include <string.h>
#include "bg_rect.h"
#include "tex_cache.h"
#include "tex_decode.h"
#include "tex_pack.h"
#include "ultra64/gs2dex.h"

#define BG_W 256
#define BG_H 192
#define STRIP_H 64
#define STRIPS (BG_H / STRIP_H)
#define TEXKEY_BG 0xB1 /* TexKey fmt: outside G_IM_FMT_* */

static uint16_t sImg[BG_W * BG_H] __attribute__((aligned(32))); /* DS RGB5A1 */
static uint32_t sPrint;          /* fingerprint of the picture in sImg, 0 = none */
static int sW, sH;               /* its size in DS pixels */
static const GeTex *sTex[STRIPS]; /* their last textures: VRAM reused by the next picture */

/* N64 texel i -> RGB 5:5:5 packed r | g << 10 | b << 20 */
static uint32_t texel(const uint8_t *img, uint32_t i, int ci, const uint16_t *tlut) {
    uint16_t c = ci ? tlut[tex_byte(img + i)] : (uint16_t)(tex_byte(img + 2 * i) << 8 | tex_byte(img + 2 * i + 1));
    return (uint32_t)(c >> 11) | (uint32_t)((c >> 6) & 31) << 10 | (uint32_t)((c >> 1) & 31) << 20;
}

static uint32_t fingerprint(const uint8_t *img, int w, int h, int ci, const uint16_t *tlut) {
    uint32_t hv = 2166136261u, n = (uint32_t)(w * h);
    hv = (hv ^ (uint32_t)(uintptr_t)img) * 16777619u;
    hv = (hv ^ (uint32_t)(w << 16 | h << 1 | ci)) * 16777619u;
    for (uint32_t k = 0; k < 97; k++) hv = (hv ^ texel(img, (k * 7919u + k * k * 31u) % n, ci, tlut)) * 16777619u;
    if (ci)
        for (int k = 0; k < 256; k++) hv = (hv ^ tlut[k]) * 16777619u;
    return hv | 1;
}

/* 5 source texels -> 4: output j takes texels j (weight 4 - j) and j + 1 (weight j + 1) */
static void reduce(const uint8_t *img, int w, int h, int ci, const uint16_t *tlut) {
    static uint32_t rows[5][BG_W];
    int ow = w * 4 / 5;
    for (int gy = 0; gy < h / 5; gy++) {
        for (int r = 0; r < 5; r++) {
            uint32_t base = (uint32_t)(gy * 5 + r) * (uint32_t)w;
            for (int gx = 0; gx < w / 5; gx++) {
                uint32_t s[5];
                for (int k = 0; k < 5; k++) s[k] = texel(img, base + (uint32_t)(gx * 5 + k), ci, tlut);
                for (int j = 0; j < 4; j++) rows[r][gx * 4 + j] = s[j] * (uint32_t)(4 - j) + s[j + 1] * (uint32_t)(j + 1);
            }
        }
        for (int j = 0; j < 4; j++) {
            uint16_t *o = sImg + (gy * 4 + j) * BG_W;
            for (int x = 0; x < ow; x++) {
                uint32_t v = rows[j][x] * (uint32_t)(4 - j) + rows[j + 1][x] * (uint32_t)(j + 1); /* x25, 10-bit fields */
                uint32_t r = ((v & 1023) * 41 + 512) >> 10, g = (((v >> 10) & 1023) * 41 + 512) >> 10,
                         b = (((v >> 20) & 1023) * 41 + 512) >> 10;
                o[x] = (uint16_t)(0x8000 | (r > 31 ? 31 : r) | (g > 31 ? 31 : g) << 5 | (b > 31 ? 31 : b) << 10);
            }
        }
    }
}

int bg_rect_draw(RspState *st, const void *bgp, int32_t z) {
    if (!st->tcache || !st->be->rect || !bgp) return 0;
    const uObjBg_t *bg = &((const uObjBg *)bgp)->b;
    uint32_t addr;
    memcpy(&addr, &bg->imagePtr, sizeof addr);
    const uint8_t *img = st->resolve(addr, st->seg);
    int w = bg->imageW >> 2, h = bg->imageH >> 2;
    int ci = bg->imageFmt == G_IM_FMT_CI && bg->imageSiz == G_IM_SIZ_8b;
    if (!img || (!ci && !(bg->imageFmt == G_IM_FMT_RGBA && bg->imageSiz == G_IM_SIZ_16b))) return 0;
    if (w <= 0 || h <= 0 || w > 320 || h > 240 || w % 5 || h % 5) return 0;
    const uint16_t *tlut = st->rdp.tlut;

    uint32_t fp = fingerprint(img, w, h, ci, tlut);
    if (fp != sPrint) {
        reduce(img, w, h, ci, tlut);
        sPrint = fp, sW = w * 4 / 5, sH = h * 4 / 5;
    }
    /* frame position: s10.2 N64 pixels -> DS pixels (x 0.8) */
    int fx = bg->frameX / 5, fy = bg->frameY / 5;
    for (int i = 0; i < STRIPS && i * STRIP_H < sH; i++) {
        TexKey k;
        memset(&k, 0, sizeof k);
        k.addr = (const uint8_t *)(sImg + i * STRIP_H * BG_W);
        k.tlut_hash = sPrint, k.w = BG_W, k.h = STRIP_H, k.fmt = TEXKEY_BG;
        const GeTex *t = tex_cache_find(st->tcache, &k);
        if (!t) {
            TexPacked p = {GE_TEX_RGB5A1, 5, 3, BG_W * STRIP_H * 2};
            t = tex_cache_put(st->tcache, &k, k.addr, &p, 0, 0, sTex[i]);
            sTex[i] = t;
            if (!t) continue;
        }
        int rows = sH - i * STRIP_H < STRIP_H ? sH - i * STRIP_H : STRIP_H;
        GeRect r;
        memset(&r, 0, sizeof r);
        r.x0 = (int16_t)fx, r.x1 = (int16_t)(fx + sW);
        r.y0 = (int16_t)(fy + i * STRIP_H), r.y1 = (int16_t)(fy + i * STRIP_H + rows);
        r.s[1] = r.s[3] = (int16_t)(sW * 16);
        r.t[2] = r.t[3] = (int16_t)(rows * 16);
        r.r = r.g = r.b = r.a = 255;
        r.z = z;
        st->be->bind_texture(st->be->ctx, t);
        st->tex_bound = t, st->tex_bound_valid = 1;
        st->be->rect(st->be->ctx, &r);
    }
    st->tex_dirty = 1; /* triangles bind their own tile again */
    return 1;
}
