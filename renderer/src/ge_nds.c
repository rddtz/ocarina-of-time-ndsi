/*
 * GeBackend for the DS geometry engine. Vertices arrive as raw N64 s16 and
 * are sent as v16; the model matrix carries the 4096 scale (mtx_convert.h).
 * Texture VRAM: banks A+B as slots 0-1 (one 256KB space), bank E holds the
 * A5I3 gray palette. Uploads queue up and are copied after VBlank.
 * This file sees libnds only, never gbi.h (their u32 typedefs differ).
 */
#include <nds.h>
#include <stdio.h>
#include "ge_nds.h"
#include "ge_layer.h"
#include "rdiv.h"

#define QUEUE_MAX 256

/* once per frame or less: main RAM (DSi .twl section), the ITCM goes to per-vertex and per-sample code */
#define GE_COLD __attribute__((section(".twl.ge_cold"), noinline))

/* Geometry commands go through one emitter (ge_gx1, gx_vertex, gx_mtx4x4); nothing reads the GE back during a
 * frame (vertex positions for decals and layers come from cpu_clip, not POS_TEST).
 * Transport: GE registers written directly (default), or with GE_GX_DMA a RAM buffer that DMA feeds to the
 * GXFIFO in the background (DMA_START_FIFO), two buffers, one filling while the other drains. In melonDS the
 * DMA path measured no faster (Kokiri bench 4120 vs 4070 VBlanks / 600 frames): the CPU, not the GE, is the
 * limit, and the DMA's bus time cancels the cheaper stores. Kept as a switch for hardware tests. */
#define GX_MTX_LOAD_4x4 0x16
#define GX_COLOR 0x20
#define GX_TEXCOORD 0x22
#define GX_VTX_16 0x23
#define GX_POLYGON_ATTR 0x29
#define GX_TEXIMAGE_PARAM 0x2A
#define GX_PLTT_BASE 0x2B
#define GX_BEGIN_VTXS 0x40
#define GX_SWAP_BUFFERS 0x50
#define GX_VIEWPORT 0x60

#ifdef GE_GX_DMA
#define GX_DMA 1           /* calico uses channels 0 and 3 */
#define GX_WORDS 6144      /* per buffer */
static u32 sGx[2][GX_WORDS] __attribute__((aligned(32)));
static int sGxBuf;
static u32 sGxLen;

static void gx_kick(void) {
    if (!sGxLen) return;
    u32 *b = sGx[sGxBuf];
    DC_FlushRange(b, sGxLen * 4);
    while (DMA_CR(GX_DMA) & DMA_BUSY) {}
    DMA_SRC(GX_DMA) = (u32)b;
    DMA_DEST(GX_DMA) = 0x4000400;
    DMA_CR(GX_DMA) = DMA_FIFO | sGxLen;
    sGxBuf ^= 1, sGxLen = 0;
}

/* all commands sent and executed (SWAP_BUFFERS waits for the VBlank in the GE, not in the FIFO) */
static int gx_idle(void) {
    return !sGxLen && !(DMA_CR(GX_DMA) & DMA_BUSY) && !(GFX_STATUS & (0x1FFu << 16));
}

__attribute__((noinline)) static u32 *gx_take_slow(u32 n) {
    gx_kick();
    u32 *q = &sGx[sGxBuf][sGxLen];
    sGxLen += n;
    return q;
}

static inline u32 *gx_take(u32 n) {
    if (__builtin_expect(sGxLen + n > GX_WORDS, 0)) return gx_take_slow(n);
    u32 *q = &sGx[sGxBuf][sGxLen];
    sGxLen += n;
    return q;
}

/* one command per header word; a parameterless command gets a 0 word after it (read either as its dummy
 * parameter or as a header of four NOPs) */
__attribute__((noinline)) void ge_gx1(u32 id, u32 p) {
    u32 *q = gx_take(2);
    q[0] = id, q[1] = p;
}

/* color, texture coordinate and v16 position in one packed header */
static inline void gx_vertex(uint8_t r, uint8_t g, uint8_t b, int16_t s, int16_t t, int16_t x, int16_t y, int16_t z) {
    u32 *q = gx_take(5);
    q[0] = GX_COLOR | GX_TEXCOORD << 8 | GX_VTX_16 << 16;
    q[1] = RGB15(r >> 3, g >> 3, b >> 3);
    q[2] = (u16)s | (u32)t << 16;
    q[3] = (u16)x | (u32)y << 16;
    q[4] = (u16)z;
}

static void gx_mtx4x4(const int32_t m[16]) {
    u32 *q = gx_take(17);
    q[0] = GX_MTX_LOAD_4x4;
    for (int i = 0; i < 16; i++) q[1 + i] = (u32)m[i];
}
#else
static void gx_kick(void) {}

static int gx_idle(void) {
    return !(GFX_STATUS & (0x1FFu << 16));
}

#ifdef GEO_CACHE
/* geo_cache.c recording a block: commands go to its buffer instead */
extern u32 *ge_rec_ptr;
void ge_rec_gx1(u32 id, u32 p);
void ge_rec_mtx(const int32_t m[16]);
#endif

/* command id -> its register (0x04000400 + id * 4); a parameterless command takes any value */
__attribute__((noinline)) void ge_gx1(u32 id, u32 p) {
#ifdef GEO_CACHE
    if (__builtin_expect(ge_rec_ptr != 0, 0)) {
        ge_rec_gx1(id, p);
        return;
    }
#endif
    *(vu32 *)(0x04000400 + id * 4) = p;
}

static inline void gx_vertex(uint8_t r, uint8_t g, uint8_t b, int16_t s, int16_t t, int16_t x, int16_t y, int16_t z) {
    GFX_COLOR = RGB15(r >> 3, g >> 3, b >> 3);
    GFX_TEX_COORD = (u16)s | (u32)t << 16;
    GFX_VERTEX16 = (u16)x | (u32)y << 16;
    GFX_VERTEX16 = (u16)z;
}

static void gx_mtx4x4(const int32_t m[16]) {
#ifdef GEO_CACHE
    if (__builtin_expect(ge_rec_ptr != 0, 0)) {
        ge_rec_mtx(m);
        return;
    }
#endif
    for (int i = 0; i < 16; i++) MATRIX_LOAD4x4 = m[i];
}
#endif

static void gx0(u32 id) {
    ge_gx1(id, 0);
}

static int sCull = GE_CULL_NONE, sAlpha = 31;
extern uint32_t ge_nds_texparam, ge_nds_pltt;
static int sVp[4] = {0, 0, 256, 192};

static struct {
    uint32_t off, bytes;
    const void *data;
} sQueue[QUEUE_MAX];
static int sQueued, sQueueDropped;
static struct {
    uint32_t off, bytes;
    const void *data;
} sPalQueue[QUEUE_MAX];
static int sPalQueued;

/* GE_ANTIALIAS=0: hard polygon edges */
#ifndef GE_ANTIALIAS
#define GE_ANTIALIAS 1
#endif

/* A translucent pixel is not drawn over one left by a translucent polygon with the same polygon ID (the DS
 * avoids double blending). The N64 blends layer over layer (text over a translucent window), so each state
 * change takes the next ID. One counter over all 64 IDs made a HUD rect share its ID with whatever translucent
 * world polygon lay under it (the second texture pass covers whole grounds): HUD digits lost strokes in some
 * frames ("150" read ":50"). The IDs are split by kind: 0-47 world, 48-62 2D layers and rectangles, 63 every
 * second texture pass (depth-equal over its own surface, never over HUD or world translucency). */
#define POLY_ID_WORLD 48
#define POLY_ID_2D 15
#define POLY_ID_EQUAL 63
static unsigned sPolyId, sPolyId2d;
static int sPolyRect; /* the next poly_fmt is a rectangle's */
static int sDepthMode;
/* POLYGON_ATTR bits libnds does not name. The N64 clips at the far plane and draws polygons of any size; the
 * DS by default hides a whole polygon that crosses the far plane (bit 12 = 0) and 1-dot polygons behind
 * DISP_1DOT_DEPTH (bit 13 = 0). */
#define POLY_FAR_CLIP (1 << 12)
#define POLY_1DOT_SHOW (1 << 13)
static int sPolyFog; /* POLY_FOG for the triangles that follow (set_poly_fog) */
#define POLY_DEPTH_EQUAL (1 << 14) /* draw where the depth equals the buffer's (second texture pass) */
static int sPolyEqual; /* POLY_DEPTH_EQUAL for the triangles that follow (set_poly_equal) */
static u32 poly_fmt(int mode, int alpha) {
    u32 cull = mode == GE_CULL_BACK ? POLY_CULL_BACK : mode == GE_CULL_FRONT ? POLY_CULL_FRONT : POLY_CULL_NONE;
    unsigned id;
    if (sPolyEqual) id = POLY_ID_EQUAL;
    else if (sPolyRect || sDepthMode == GE_DEPTH_FLAT)
        id = POLY_ID_WORLD + (sPolyId2d = sPolyId2d + 1 < POLY_ID_2D ? sPolyId2d + 1 : 0);
    else
        id = sPolyId = sPolyId + 1 < POLY_ID_WORLD ? sPolyId + 1 : 0;
    return POLY_ALPHA(alpha) | cull | POLY_ID(id) | POLY_FAR_CLIP | POLY_1DOT_SHOW | (sPolyFog ? POLY_FOG : 0) |
           (sPolyEqual ? POLY_DEPTH_EQUAL : 0);
}

/* Fog registers are read while the rendering engine draws, which starts shortly after the VBlank that swaps
 * in the flushed frame: the frame's fog is latched at glFlush and written right after that VBlank. */
static GeFog sFogNext, sFogFlushed;
static int sFogNextOn, sFogFlushedOn;

static void set_fog(void *ctx, const GeFog *f) {
    (void)ctx;
    sFogNextOn = f != 0;
    if (f) sFogNext = *f;
}

static void set_poly_fog(void *ctx, int on) {
    (void)ctx;
    sPolyFog = on;
}

static void set_poly_equal(void *ctx, int on) {
    (void)ctx;
    sPolyEqual = on;
}

static void fog_latch(void) {
    sFogFlushed = sFogNext;
    sFogFlushedOn = sFogNextOn;
    sFogNextOn = 0;
}

static void fog_apply(void) {
    if (!sFogFlushedOn) {
        glDisable(GL_FOG);
        return;
    }
    const GeFog *f = &sFogFlushed;
    /* the N64 blends the fog color only (OoT often gives it alpha 0): keep pixels opaque */
    GFX_FOG_COLOR = RGB15(f->r >> 3, f->g >> 3, f->b >> 3) | 31u << 16;
    GFX_FOG_OFFSET = f->offset;
    for (int i = 0; i < 32; i++) GFX_FOG_TABLE[i] = f->table[i];
    GFX_CONTROL = (GFX_CONTROL & ~(0xF00 | GL_FOG_ONLY_ALPHA)) | (f->shift << 8) | GL_FOG;
}

static void load4x4(const int32_t m[16]) {
    gx_mtx4x4(m);
}

/* The game's matrices as last loaded, and clip = modelview * projection as the GE computes it (20.12,
 * truncated), for cpu_clip */
static int32_t sMv[16], sProj[16], sClipM[16];
static int sClipDirty = 1;
static int sSkyOn; /* the sky's or a decal's matrices are loaded over the game's (clip_push) */

static void clip_update(void) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            int64_t acc = 0;
            for (int k = 0; k < 4; k++) acc += (int64_t)sMv[i * 4 + k] * sProj[k * 4 + j];
            sClipM[i * 4 + j] = (int32_t)(acc >> 12);
        }
    sClipDirty = 0;
}

/* clip coordinates of a v16 vertex with the current matrices: what POS_TEST returns, without the readback */
static void cpu_clip(const GeVtx *v, int32_t c[4]) {
    if (sClipDirty) clip_update();
    for (int j = 0; j < 4; j++)
        c[j] = (int32_t)(((int64_t)v->x * sClipM[j] + (int64_t)v->y * sClipM[4 + j] + (int64_t)v->z * sClipM[8 + j] +
                          ((int64_t)sClipM[12 + j] << 12)) >> 12);
}

int ge_nds_vram_banks = 2; /* 2: A+B (256K), 4: A-D (512K; the sub screen must not use C) */

static int sCapture; /* bank D held by a display capture (below) */

static void map_texture_banks(void) {
    vramSetBankA(VRAM_A_TEXTURE_SLOT0);
    vramSetBankB(VRAM_B_TEXTURE_SLOT1);
    if (ge_nds_vram_banks == 4) {
        vramSetBankC(VRAM_C_TEXTURE_SLOT2);
        if (sCapture != 2) vramSetBankD(VRAM_D_TEXTURE_SLOT3);
    }
}

static void map_lcd_banks(void) {
    vramSetBankA(VRAM_A_LCD);
    vramSetBankB(VRAM_B_LCD);
    if (ge_nds_vram_banks == 4) {
        vramSetBankC(VRAM_C_LCD);
        vramSetBankD(VRAM_D_LCD);
    }
}

static void use_irq(void);
GE_COLD void ge_nds_init(void) {
    map_texture_banks();
    /* A5I3 palette: 8 grays at palette offset 0 */
    vramSetBankE(VRAM_E_LCD);
    for (int i = 0; i < 8; i++) {
        int g = i * 31 / 7;
        VRAM_E[i] = (u16)RGB15(g, g, g);
        VRAM_E[GE_PAL_A5I3_WHITE / 2 + i] = (u16)RGB15(31, 31, 31);
    }
    vramSetBankE(VRAM_E_TEX_PALETTE);
    glEnable(GL_TEXTURE_2D | GL_BLEND);
#if GE_ANTIALIAS
    glEnable(GL_ANTIALIAS); /* the N64 anti-aliases most surfaces */
#endif
    GFX_TEX_FORMAT = 0;
    GFX_PAL_FORMAT = 0;
    irqSet(IRQ_VCOUNT, use_irq);
    lcdSetVCountCompare(true, 191);
    irqEnable(IRQ_VCOUNT);
}

/* Texture data copied in one VBlank: the copy maps the texture banks to the CPU, and the 3D engine starts on the
 * swapped frame at line 214 on hardware, 22 lines after the VBlank starts. In melonDS the copy took a line per 3.6K
 * (the pause screen opening: 121K, done at line 226). A frame with more holds its swap (end_frame) while the
 * copy goes on over the next VBlanks; the old frame stays on screen meanwhile, its textures untouched. */
#define VBL_UPLOAD_BYTES (48u * 1024u)
static int sQueueHead;          /* first upload not copied yet */
static uint32_t sQueuedBytes;   /* bytes of sQueue[sQueueHead..] */
static int sSwapHeld;           /* the frame's swap waits for its uploads (vblank_work) */

/* copy the queued palettes and textures, at most about max bytes of textures (at least one); 1: all copied */
static int tex_sync_part(uint32_t max) {
    if (sPalQueued) {
        vramSetBankE(VRAM_E_LCD);
        for (int i = 0; i < sPalQueued; i++) {
            DC_FlushRange(sPalQueue[i].data, sPalQueue[i].bytes);
            dmaCopyWords(3, sPalQueue[i].data, (u8 *)VRAM_E + sPalQueue[i].off, sPalQueue[i].bytes);
        }
        vramSetBankE(VRAM_E_TEX_PALETTE);
        sPalQueued = 0;
    }
    if (sQueueHead == sQueued) {
        sQueued = sQueueHead = 0, sQueuedBytes = 0;
        return 1;
    }
    uint32_t done = 0;
    map_lcd_banks();
    while (sQueueHead < sQueued && (!done || done + sQueue[sQueueHead].bytes <= max)) {
        int i = sQueueHead++;
        DC_FlushRange(sQueue[i].data, sQueue[i].bytes);
        dmaCopyWords(3, sQueue[i].data, (u8 *)VRAM_A + sQueue[i].off, sQueue[i].bytes);
        done += sQueue[i].bytes;
    }
    map_texture_banks();
    sQueuedBytes -= done;
    if (sQueueHead < sQueued) return 0;
    sQueued = sQueueHead = 0, sQueuedBytes = 0;
    return 1;
}

void ge_nds_tex_sync(void) {
    tex_sync_part(UINT32_MAX);
}

int ge_nds_queue_dropped(void) {
    return sQueueDropped;
}

extern volatile int ge_nds_vblank_pending;
extern int ge_nds_vblank_worker;
int ge_nds_vblank_work(void);
GE_COLD static void begin_frame(void *ctx) {
    (void)ctx;
    while (ge_nds_vblank_pending) swiWaitForVBlank(); /* the last frame's uploads come first */
    ge_layer_begin_frame();
    ge_gx1(GX_POLYGON_ATTR, poly_fmt(sCull, sAlpha));
    ge_gx1(GX_BEGIN_VTXS, GL_TRIANGLES);
}

/* per-frame GE usage: peak polygon and vertex RAM entries, frames over the 2048/6144 limit */
static unsigned sPolyPeak, sVtxPeak, sOverflows, sSyncLinePeak;
int ge_nds_ram_full;

/* A frame's final use: at the end of end_frame the GE is behind the CPU, and the swap at VBlank clears the counters.
 * Read in the last visible line; the last reading before a swap is the whole frame's. */
static volatile uint16_t sLineUse[2];
static uint16_t sUsed[2];
static void use_irq(void) {
    sLineUse[0] = GFX_POLYGON_RAM_USAGE, sLineUse[1] = GFX_VERTEX_RAM_USAGE;
}

void ge_nds_ram_used(unsigned out[2]) {
    out[0] = sUsed[0], out[1] = sUsed[1];
}

/* the frame was swapped in at this VBlank */
static void use_latch(void) {
    sUsed[0] = sLineUse[0], sUsed[1] = sLineUse[1];
    if (sUsed[0] > sPolyPeak) sPolyPeak = sUsed[0];
    if (sUsed[1] > sVtxPeak) sVtxPeak = sUsed[1];
}

void ge_nds_ram_take(unsigned out[3]) {
    out[0] = sPolyPeak, out[1] = sVtxPeak, out[2] = sOverflows;
    sPolyPeak = sVtxPeak = sOverflows = 0;
}

unsigned ge_nds_sync_line_take(void) {
    unsigned l = sSyncLinePeak;
    sSyncLinePeak = 0;
    return l;
}

/* sCapture 1: capture the frame flushed next; 2: bank D is the capture target (LCD) */

GE_COLD void ge_nds_capture_arm(void) {
    if (ge_nds_vram_banks == 4) sCapture = 1;
}

GE_COLD const uint16_t *ge_nds_capture_pixels(void) {
    return sCapture == 2 && !(REG_DISPCAPCNT & DCAP_ENABLE) ? VRAM_D : 0;
}

GE_COLD void ge_nds_capture_release(void) {
    if (sCapture == 2) vramSetBankD(VRAM_D_TEXTURE_SLOT3);
    sCapture = 0;
}

GE_COLD static void end_frame(void *ctx) {
    (void)ctx;
    if (sSkyOn) ge_nds_sky_end();
    {
        /* the GE is behind the CPU: counts of the part of the frame it has processed (stats only) */
        unsigned p = GFX_POLYGON_RAM_USAGE, v = GFX_VERTEX_RAM_USAGE;
        if (p > sPolyPeak) sPolyPeak = p;
        if (v > sVtxPeak) sVtxPeak = v;
        if (GFX_CONTROL & (1 << 13)) { /* RAM overflow: the rest of the frame was dropped */
            sOverflows++;
            ge_nds_ram_full = 1;
            GFX_CONTROL |= 1 << 13; /* acknowledge */
        }
    }
    /* translucent polygons in submission order, as the N64 paints them; depth = clip W (set_depth) */
    sSwapHeld = sQueuedBytes > VBL_UPLOAD_BYTES;
    if (!sSwapHeld) ge_gx1(GX_SWAP_BUFFERS, GL_TRANS_MANUALSORT | GL_WBUFFERING);
    gx_kick();
    fog_latch();
    if (ge_nds_vblank_worker) {
        /* the work of the coming VBlank runs on the worker thread (gfx_nds.c): the game goes on meanwhile */
        ge_nds_vblank_pending = 1;
        return;
    }
    do {
        while (!gx_idle()) {}
        swiWaitForVBlank();
    } while (!ge_nds_vblank_work());
}

/* the 3D engine starts rendering the swapped list in VBlank (line 214 on hardware): texture VRAM must be mapped
 * back by then */
static void sync_line_note(void) {
    unsigned line = REG_VCOUNT;
    if (line > sSyncLinePeak) sSyncLinePeak = line;
}

/* the frame flushed by end_frame reached the GE (its swap happens at this VBlank) */
GE_COLD int ge_nds_frame_sent(void) {
    return gx_idle();
}

/* After the swap at VBlank, before the 3D engine starts on the new list (line 215 on hardware): the frame's
 * fog, texture and palette uploads, a display capture. On the VBlank worker thread when there is one. */
volatile int ge_nds_vblank_pending;
int ge_nds_vblank_worker;
int ge_nds_vblank_work(void) {
    if (sSwapHeld) {
        /* the old frame is still shown (its fog stays): this VBlank's share of the uploads, then the swap, which
         * happens at the next VBlank (the GE has nothing else left to process) */
        if (tex_sync_part(VBL_UPLOAD_BYTES)) {
            sSwapHeld = 0;
            ge_gx1(GX_SWAP_BUFFERS, GL_TRANS_MANUALSORT | GL_WBUFFERING);
            gx_kick();
        }
        sync_line_note();
        return 0;
    }
    use_latch();
    fog_apply();
    ge_nds_tex_sync();
    if (sCapture == 1) {
        /* the frame just swapped in is rendered and shown from line 0: capture its 3D output */
        vramSetBankD(VRAM_D_LCD);
        REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) | DCAP_SRC_A(DCAP_SRC_A_3DONLY) | DCAP_SIZE(3) |
                         DCAP_OFFSET(0) | DCAP_BANK(3);
        sCapture = 2;
    }
    sync_line_note();
    return 1;
}

/* The sky (GE_DEPTH_SKY): a cube of +-64 units around the eye, drawn without the z-buffer. Scaling clip X, Y and W
 * together keeps the picture and moves the depth, so one projection matrix (modelview * projection * scale, Z 0)
 * puts the whole cube behind the world (W under 800) and the GE clips and textures it: no layers, no CPU clipping.
 * The corners go to W 4080; what the view shows of the cube is at W 1440 or more. */
#define SKY_R 64
#define SKY_W_MAX 0xFF0000
#define SKY_VTX_SHIFT 3 /* vertices sent times 8: the matrix has to fit 32 bits */
/* the scale in 24.8 for the matrices as loaded; 0: a view too wide or too narrow, or a cube not around the eye */
GE_COLD int32_t ge_nds_sky_scale(void) {
    static int32_t sScale;
    static int32_t sFor[16];
    if (ge_portal_rec) return 0;
    if (sSkyOn) return sScale;
    if (sClipDirty) clip_update();
    if (!memcmp(sFor, sClipM, sizeof sFor)) return sScale;
    memcpy(sFor, sClipM, sizeof sFor);
    sScale = 0;
    float g[4], o[4];
    for (int j = 0; j < 4; j++) {
        float a = sClipM[j], b = sClipM[4 + j], c = sClipM[8 + j];
        g[j] = __builtin_sqrtf(a * a + b * b + c * c) * (SKY_R / 4096.0f);
        o[j] = __builtin_fabsf((float)sClipM[12 + j]);
    }
    if (g[3] <= 0 || g[0] <= 0 || g[1] <= 0) return 0;
    if (o[0] > g[3] / 32 || o[1] > g[3] / 32 || o[3] > g[3] / 32) return 0;
    float tx = g[3] / g[0], ty = g[3] / g[1];
    if (tx * tx + ty * ty > 1.4f) return 0; /* the screen's corner ray within 50 degrees of the view axis */
    float k = SKY_W_MAX / (g[3] * 1.7321f);
    for (int j = 0; j < 4; j++)
        if (j != 2 && g[j] * k * (4096.0f / SKY_R / (1 << SKY_VTX_SHIFT)) > 2.0e9f) return 0;
    return sScale = (int32_t)(k * 256.0f);
}

/* m as the whole modelview * projection, until ge_nds_sky_end */
GE_COLD static void clip_push(const int32_t m[16]) {
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    if (!sSkyOn) gx0(GX_MTX_PUSH);
    gx_mtx4x4(m);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    if (sSkyOn) return;
    gx0(GX_MTX_PUSH);
    gx0(GX_MTX_IDENTITY);
    sSkyOn = 1;
}

GE_COLD static void sky_begin(int32_t k) {
    int32_t m[16];
    for (int i = 0; i < 16; i++)
        m[i] = (i & 3) == 2 ? 0 : (int32_t)(((int64_t)sClipM[i] * k) >> (i < 12 ? 8 + SKY_VTX_SHIFT : 8));
    clip_push(m);
}

GE_COLD void ge_nds_sky_end(void) {
    if (!sSkyOn) return;
    sSkyOn = 0;
#ifdef GEO_CACHE
    u32 *rec = ge_rec_ptr; /* not a command of the block being recorded */
    ge_rec_ptr = 0;
#endif
    ge_gx1(GX_MTX_POP, 1);
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    ge_gx1(GX_MTX_POP, 1);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
#ifdef GEO_CACHE
    ge_rec_ptr = rec;
#endif
}

GE_COLD static void sky_triangle(const GeVtx *const v[3], int32_t k) {
    if (!sSkyOn) sky_begin(k);
    for (int i = 0; i < 3; i++)
        gx_vertex(v[i]->r, v[i]->g, v[i]->b, v[i]->s, v[i]->t, (int16_t)(v[i]->x * (1 << SKY_VTX_SHIFT)),
                  (int16_t)(v[i]->y * (1 << SKY_VTX_SHIFT)), (int16_t)(v[i]->z * (1 << SKY_VTX_SHIFT)));
}

GE_COLD static void set_viewport(void *ctx, int x, int y, int w, int h) {
    (void)ctx;
    if (w <= 0 || h <= 0) return;
    sVp[0] = x, sVp[1] = y, sVp[2] = w, sVp[3] = h;
    /* DS viewport is (x1, y1, x2, y2) with y counted from the bottom. */
    ge_gx1(GX_VIEWPORT, (u32)x | (u32)(192 - (y + h)) << 8 | (u32)(x + w - 1) << 16 | (u32)(191 - y) << 24);
}

static void load_projection(void *ctx, const int32_t m[16]) {
    (void)ctx;
    if (sSkyOn) ge_nds_sky_end();
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    load4x4(m);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    for (int i = 0; i < 16; i++) sProj[i] = m[i];
    sClipDirty = 1;
}

static void load_modelview(void *ctx, const int32_t m[16]) {
    (void)ctx;
    if (sSkyOn) ge_nds_sky_end();
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    load4x4(m);
    for (int i = 0; i < 16; i++) sMv[i] = m[i];
    sClipDirty = 1;
}

static void set_poly(void *ctx, int cull, int alpha31) {
    (void)ctx;
    sCull = cull;
    sAlpha = alpha31;
    /* Polygon attributes latch on the next BEGIN_VTXS. */
    ge_gx1(GX_POLYGON_ATTR, poly_fmt(sCull, sAlpha));
    ge_gx1(GX_BEGIN_VTXS, GL_TRIANGLES);
}

static inline void vertex(const GeVtx *v) {
#ifdef GE_GX_DMA
    gx_vertex(v->r, v->g, v->b, v->s, v->t, v->x, v->y, v->z);
#else
    /* gx_vertex's words straight from GeVtx's: (x, y), (s, t) and (r, g, b, a) word loads */
    typedef u32 __attribute__((may_alias)) WordA;
    const WordA *w = (const WordA *)v;
    u32 c = w[2];
    GFX_COLOR = (c >> 3 & 0x1F) | (c >> 6 & 0x3E0) | (c >> 9 & 0x7C00);
    GFX_TEX_COORD = w[1];
    GFX_VERTEX16 = w[0];
    GFX_VERTEX16 = (u16)v->z;
#endif
}

/* Depth (set_depth). The frame is W-buffered: a pixel's depth is its clip W (20.12, 24 bits), linear in distance,
 * so far geometry does not z-fight. No-z layers and decals rewrite each vertex's clip coordinates with the position
 * test hijack of the SM64 DS port (Hydr8gon; sm64-DSi / Kuratius sm64, src/nds/nds_renderer.c): POS_TEST projects
 * the vertex with the current matrices, then it is sent as (1, 1, 1) through an identity modelview and the
 * projection diag(X', Y', Z', W'). Scaling X, Y, Z with W keeps the screen position. */
static int32_t sDepth;

static void set_depth(void *ctx, int mode, int32_t d) {
    (void)ctx;
    int flat = mode == GE_DEPTH_FLAT, was = sDepthMode == GE_DEPTH_FLAT;
    if (sSkyOn && mode != sDepthMode) ge_nds_sky_end();
    sDepthMode = mode;
    sDepth = d;
    if (flat != was) { /* the polygon ID range changes (poly_fmt) */
        ge_gx1(GX_POLYGON_ATTR, poly_fmt(sCull, sAlpha));
        ge_gx1(GX_BEGIN_VTXS, GL_TRIANGLES);
    }
}

/* DECAL lift: W' = W - DECAL_LIFT - W / 1024. W-buffer depth keeps 16 bits of the polygon's largest W, so a big
 * ground polygon reaching 2^20 (4096 N64 units at MTX_GE_CLIP_SHIFT 4) has depth steps of 256: a decal
 * on it needs 2 steps (2 N64 units). */
#define DECAL_LIFT 512

static int32_t sat(int64_t v) {
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

/* v * num / den (den > 0) */
static int32_t mul_div(int32_t v, int32_t num, int32_t den) {
    return sat(div64((int64_t)v * num, den));
}

/* a vertex at clip coordinates (x, y, z, w) with color and texture coordinate: needs the identity modelview,
 * the projection matrix selected */
__attribute__((noinline)) void ge_vertex_clip(uint8_t r, uint8_t g, uint8_t b, int16_t s, int16_t t, int32_t x,
                                                  int32_t y, int32_t z, int32_t w) {
    const int32_t m[16] = {x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, w};
    gx_mtx4x4(m);
    gx_vertex(r, g, b, s, t, 1 << 12, 1 << 12, 1 << 12);
}

/* Clip coordinates c0 + u * e1 + v * e2 for u, v in {0, 1} (ge_clip_vtx): one projection matrix for a whole
 * triangle or rectangle instead of one per vertex. Rows 0, 1 and 3 of the row-vector matrix are e1, e2 and c0;
 * the GE's 64-bit sum (u * e1 + v * e2) * 4096 / 4096 + c0 gives the same clip coordinates exactly. 0: an edge
 * does not fit 32 bits (send per vertex with ge_vertex_clip). */
__attribute__((noinline)) int ge_clip_basis(const int32_t c0[4], const int32_t c1[4], const int32_t c2[4]) {
    int32_t m[16];
    for (int i = 0; i < 4; i++) {
        int64_t d1 = (int64_t)c1[i] - c0[i], d2 = (int64_t)c2[i] - c0[i];
        if (d1 != (int32_t)d1 || d2 != (int32_t)d2) return 0;
        m[i] = (int32_t)d1, m[4 + i] = (int32_t)d2, m[8 + i] = 0, m[12 + i] = c0[i];
    }
    gx_mtx4x4(m);
    return 1;
}

__attribute__((noinline)) void ge_clip_vtx(uint8_t r, uint8_t g, uint8_t b, int16_t s, int16_t t, int u, int v) {
    gx_vertex(r, g, b, s, t, (int16_t)(u << 12), (int16_t)(v << 12), 0);
}

void ge_cpu_clip(const GeVtx *v, int32_t c[4]) {
    cpu_clip(v, c);
}
#define pos_test ge_cpu_clip

#ifdef RSP_PICK_X
/* debug probe (RSP_PICK_X/Y): does this triangle, with the current matrices, cover DS pixel (px, py)? *w: its
 * clip W there (12-bit fraction, nearest vertex). Before any depth rewrite: the screen position is the same. */
GE_COLD int ge_nds_pick(const GeVtx *a, const GeVtx *b, const GeVtx *c, int px, int py, int32_t *w) {
    const GeVtx *v[3] = {a, b, c};
    int64_t x[3], y[3];
    int32_t wmin = INT32_MAX;
    for (int i = 0; i < 3; i++) {
        int32_t q[4];
        pos_test(v[i], q);
        if (q[3] <= 0) return 0; /* behind the camera: skip, the probe is about visible surfaces */
        if (q[3] < wmin) wmin = q[3];
        x[i] = sVp[0] * 16 + (int64_t)(q[0] + q[3]) * sVp[2] * 8 / q[3]; /* 1/16 px */
        y[i] = sVp[1] * 16 + (int64_t)(q[3] - q[1]) * sVp[3] * 8 / q[3];
    }
    int64_t X = px * 16 + 8, Y = py * 16 + 8, s = 0;
    int neg = 0, pos = 0;
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3;
        s = (x[j] - x[i]) * (Y - y[i]) - (y[j] - y[i]) * (X - x[i]);
        neg |= s < 0, pos |= s > 0;
    }
    *w = wmin;
    if (neg && pos) return 0;
    /* 1: counter-clockwise on screen (y down), 2: clockwise */
    int64_t area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
    return area < 0 ? 1 : 2;
}
#endif

/* clip coordinates c[3][4] -> the ones sent; 0: nothing to draw. A vertex's three decal quotients share their
 * denominator: one reciprocal (rdiv.h, the same results as mul_div) */
GE_COLD static int depth_rewrite(int32_t c[3][4]) {
    int32_t lo = c[0][3], hi = c[0][3];
    for (int i = 1; i < 3; i++) {
        if (c[i][3] < lo) lo = c[i][3];
        if (c[i][3] > hi) hi = c[i][3];
    }
    if (hi <= 0) return 0; /* behind the camera */
    int mode = sDepthMode;
    if (mode == GE_DEPTH_FLAT && (lo <= 0 || hi > lo * 16)) mode = GE_DEPTH_FAR; /* X / W would blow up */
    for (int i = 0; i < 3; i++) {
        int32_t *v = c[i], w = v[3];
        if (mode == GE_DEPTH_DECAL) {
            if (w <= 0) continue;
            int32_t w2 = w > 4 * DECAL_LIFT ? w - DECAL_LIFT - (w >> 10) : w - (w >> 2);
            RDiv k;
            rdiv_init(&k, w);
            v[0] = rdiv_q(&k, (int64_t)v[0] * w2), v[1] = rdiv_q(&k, (int64_t)v[1] * w2);
            v[2] = rdiv_q(&k, (int64_t)v[2] * w2);
            v[3] = w2;
        } else {
            int32_t den = mode == GE_DEPTH_FLAT ? w : hi;
            v[0] = mul_div(v[0], sDepth, den), v[1] = mul_div(v[1], sDepth, den);
            v[2] = 0; /* ndc z 0: no near / far clipping, as the N64 draws no-z polygons */
            v[3] = mode == GE_DEPTH_FLAT ? sDepth : mul_div(w, sDepth, hi);
        }
    }
    return 1;
}

static void triangle_other(const GeVtx *a, const GeVtx *b, const GeVtx *c);
static void decal_triangle(const GeVtx *a, const GeVtx *b, const GeVtx *c);

/* the game-depth triangle inline, the rest in triangle_other: this one saves no registers for them */
static void triangle(void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    (void)ctx;
    if (__builtin_expect(!ge_portal_rec && sDepthMode == GE_DEPTH_GAME, 1)) {
        vertex(a);
        vertex(b);
        vertex(c);
        return;
    }
    triangle_other(a, b, c);
}

__attribute__((noinline)) static void triangle_other(const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    if (ge_portal_rec) { /* an off-screen target: kept for ge_portal_draw */
        ge_portal_record(a, b, c, sCull, sAlpha, sPolyEqual);
        return;
    }
    if (sDepthMode == GE_DEPTH_GAME) {
        vertex(a);
        vertex(b);
        vertex(c);
        return;
    }
    if (sDepthMode != GE_DEPTH_DECAL) {
        const GeVtx *v[3] = {a, b, c};
        if (sDepthMode == GE_DEPTH_SKY) sky_triangle(v, sDepth);
        else ge_layer_triangle(v, sDepth);
        return;
    }
    decal_triangle(a, b, c);
}

#ifdef DECAL_DIRECT
/* A decal whose W changes by less than 2 times: clip X, Y, Z and W all scaled by 1 - 2^-n keep the screen position
 * and pull it toward the camera, by DECAL_LIFT + W / 1024 to 4 times that. The matrix serves all the triangles with
 * the same modelview and n. 0: not such a triangle */
GE_COLD static int decal_direct(const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    static int sN;
    const GeVtx *v[3] = {a, b, c};
    if (sClipDirty) clip_update();
    int32_t lo = INT32_MAX, hi = INT32_MIN;
    for (int i = 0; i < 3; i++) {
        int32_t w = (int32_t)(((int64_t)v[i]->x * sClipM[3] + (int64_t)v[i]->y * sClipM[7] +
                               (int64_t)v[i]->z * sClipM[11] + ((int64_t)sClipM[15] << 12)) >> 12);
        if (w < lo) lo = w;
        if (w > hi) hi = w;
    }
    if (lo <= 4 * DECAL_LIFT || hi >> 1 > lo) return 0;
    int n = 2;
    int32_t need = DECAL_LIFT + (lo >> 10);
    while (n < 9 && lo >> (n + 1) >= need) n++;
    if (!sSkyOn || n != sN) {
        int32_t m[16];
        for (int i = 0; i < 16; i++) m[i] = sClipM[i] - (sClipM[i] >> n);
        clip_push(m);
        sN = n;
    }
    vertex(a);
    vertex(b);
    vertex(c);
    return 1;
}
#endif

/* a decal: pulled toward the camera (depth_rewrite), sent through clip coordinates */
GE_COLD static void decal_triangle(const GeVtx *a, const GeVtx *b, const GeVtx *c) {
#ifdef DECAL_DIRECT
    if (decal_direct(a, b, c)) return;
    if (sSkyOn) ge_nds_sky_end();
#endif
    const GeVtx *v[3] = {a, b, c};
    int32_t clip[3][4];
    for (int i = 0; i < 3; i++) pos_test(v[i], clip[i]);
    if (!depth_rewrite(clip)) return;
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    gx0(GX_MTX_PUSH);
    gx0(GX_MTX_IDENTITY);
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    gx0(GX_MTX_PUSH);
    if (ge_clip_basis(clip[0], clip[1], clip[2])) {
        ge_clip_vtx(a->r, a->g, a->b, a->s, a->t, 0, 0);
        ge_clip_vtx(b->r, b->g, b->b, b->s, b->t, 1, 0);
        ge_clip_vtx(c->r, c->g, c->b, c->s, c->t, 0, 1);
    } else {
        for (int i = 0; i < 3; i++)
            ge_vertex_clip(v[i]->r, v[i]->g, v[i]->b, v[i]->s, v[i]->t, clip[i][0], clip[i][1], clip[i][2],
                           clip[i][3]);
    }
    ge_gx1(GX_MTX_POP, 1);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    ge_gx1(GX_MTX_POP, 1);
}

#ifdef GEO_CACHE
/* geo_cache.c: the triangle of the recording backend. Game-depth triangles go to the block's buffer as packed
 * vertices (color, texture coordinate, v16); anything else (layers, decals, off-screen targets) depends on the
 * camera or the frame: the recording is abandoned and the triangle drawn as usual. */
u32 *ge_rec_take(u32 n);
void geo_rec_abort(void);
GE_COLD void ge_nds_rec_triangle(void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    if (ge_rec_ptr && !ge_portal_rec && sDepthMode == GE_DEPTH_GAME) {
        u32 *q = ge_rec_take(15);
        if (q) {
            extern void geo_rec_colors(const u32 *q, const GeVtx *a, const GeVtx *b, const GeVtx *c);
            const GeVtx *v[3] = {a, b, c};
            typedef u32 __attribute__((may_alias)) WordA;
            for (int i = 0; i < 3; i++, q += 5) {
                const WordA *w = (const WordA *)v[i];
                u32 col = w[2];
                q[0] = GX_COLOR | GX_TEXCOORD << 8 | GX_VTX_16 << 16;
                q[1] = (col >> 3 & 0x1F) | (col >> 6 & 0x3E0) | (col >> 9 & 0x7C00);
                q[2] = w[1];
                q[3] = w[0];
                q[4] = (u16)v[i]->z;
            }
            geo_rec_colors(q - 15, a, b, c);
            return;
        }
    }
    if (ge_rec_ptr) {
        geo_rec_abort();
    }
    triangle(ctx, a, b, c);
}

/* the backend state a block leaves behind (geo_cache.c restores it when it replays the block) */
GE_COLD void ge_nds_state_get(GeNdsState *s) {
    s->cull = sCull, s->alpha = sAlpha, s->poly_fog = sPolyFog, s->poly_equal = sPolyEqual;
    s->depth_mode = sDepthMode, s->depth = sDepth;
    for (int i = 0; i < 16; i++) s->mv[i] = sMv[i];
    s->texparam = ge_nds_texparam, s->pltt = ge_nds_pltt;
}

GE_COLD void ge_nds_state_set(const GeNdsState *s) {
    sCull = s->cull, sAlpha = s->alpha, sPolyFog = s->poly_fog, sPolyEqual = s->poly_equal;
    sDepthMode = s->depth_mode, sDepth = s->depth;
    for (int i = 0; i < 16; i++) sMv[i] = s->mv[i];
    sClipDirty = 1;
    ge_nds_texparam = s->texparam, ge_nds_pltt = s->pltt;
}

/* cached blocks go to the GXFIFO by DMA (channel 1: calico uses 0 and 3), in the background */
#define GEO_DMA 1
GE_COLD int ge_nds_dma_busy(void) {
    return (DMA_CR(GEO_DMA) & DMA_BUSY) != 0;
}

GE_COLD void ge_nds_dma_wait(void) {
    while (DMA_CR(GEO_DMA) & DMA_BUSY) {}
    if (sSkyOn) ge_nds_sky_end(); /* a block's own matrices follow */
}

/* words must be out of the data cache (ge_nds_dc_flush) */
GE_COLD void ge_nds_dma_send(const u32 *w, u32 n) {
    while (DMA_CR(GEO_DMA) & DMA_BUSY) {}
    if (sSkyOn) ge_nds_sky_end();
    if (!n) return;
    DMA_SRC(GEO_DMA) = (u32)w;
    DMA_DEST(GEO_DMA) = 0x4000400;
    DMA_CR(GEO_DMA) = DMA_FIFO | n;
}

GE_COLD void ge_nds_dc_flush(const void *p, u32 bytes) {
    DC_FlushRange(p, bytes);
}

/* n world polygon IDs, as poly_fmt takes them: returns the one before the first (the caller counts on from it) */
GE_COLD unsigned ge_nds_poly_world_take(unsigned n) {
    unsigned id = sPolyId;
    sPolyId = (sPolyId + n) % POLY_ID_WORLD;
    return id;
}
#endif

static void tex_upload(void *ctx, uint32_t vram_off, const void *data, uint32_t bytes) {
    (void)ctx;
    if (sQueued == QUEUE_MAX) {
        sQueueDropped++;
        return;
    }
    sQueue[sQueued].off = vram_off;
    sQueue[sQueued].data = data;
    sQueue[sQueued].bytes = bytes;
    sQueued++;
    sQueuedBytes += bytes;
}

static void pal_upload(void *ctx, uint32_t pal_off, const void *data, uint32_t bytes) {
    (void)ctx;
    if (sPalQueued == QUEUE_MAX) {
        sQueueDropped++;
        return;
    }
    sPalQueue[sPalQueued].off = pal_off;
    sPalQueue[sPalQueued].data = data;
    sPalQueue[sPalQueued].bytes = bytes;
    sPalQueued++;
}

/* the frame being made has more new textures than the staging buffer: no swap comes before they are copied */
GE_COLD static void upload_flush(void *ctx) {
    (void)ctx;
    do swiWaitForVBlank();
    while (!tex_sync_part(VBL_UPLOAD_BYTES));
}

uint32_t ge_nds_texparam, ge_nds_pltt; /* the texture bound last (ge_portal.c) */
static void bind_texture(void *ctx, const GeTex *t) {
    (void)ctx;
    if (!t) {
        ge_gx1(GX_TEXIMAGE_PARAM, 0);
        ge_nds_texparam = 0;
    } else {
        u32 f = (t->vram_off >> 3) | ((u32)t->log_w << 20) | ((u32)t->log_h << 23) | ((u32)t->format << 26) |
                TEXGEN_TEXCOORD;
        if (t->repeat_s) f |= GL_TEXTURE_WRAP_S;
        if (t->repeat_t) f |= GL_TEXTURE_WRAP_T;
        if (t->mirror_s) f |= GL_TEXTURE_FLIP_S | GL_TEXTURE_WRAP_S;
        if (t->mirror_t) f |= GL_TEXTURE_FLIP_T | GL_TEXTURE_WRAP_T;
        if (t->color0_transparent) f |= GL_TEXTURE_COLOR0_TRANSPARENT;
        ge_gx1(GX_TEXIMAGE_PARAM, f);
        ge_gx1(GX_PLTT_BASE, t->pal_off >> 4);
        ge_nds_texparam = f, ge_nds_pltt = t->pal_off >> 4;
    }
    ge_gx1(GX_BEGIN_VTXS, GL_TRIANGLES);
}

/* debug: log the rects of one frame (DSi game build provides dsi_log) */
extern void dsi_print(const char *s) __attribute__((weak));
int ge_nds_dump_rects;

/* Screen quad over the full screen, at its layer depth. A few dozen per frame: main RAM. */
GE_COLD static void rect(void *ctx, const GeRect *r) {
    (void)ctx;
    if (sSkyOn) ge_nds_sky_end();
    if (ge_nds_dump_rects > 0 && dsi_print) {
        char b[96];
        ge_nds_dump_rects--;
        extern uint64_t rsp_dbg_combine;
        extern uint32_t rsp_dbg_other_h;
        extern uint8_t rsp_dbg_prim[4];
        siprintf(b, "R%d,%d a%02x t%d %06lx", r->x0, r->y0, r->a, (int)((rsp_dbg_other_h >> 20) & 3),
                 (unsigned long)(rsp_dbg_combine >> 32) & 0xFFFFFF);
        dsi_print(b);
    }
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    gx0(GX_MTX_PUSH);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    gx0(GX_MTX_PUSH);
    gx0(GX_MTX_IDENTITY);
    ge_gx1(GX_VIEWPORT, 0 | 0 << 8 | 255u << 16 | 191u << 24);
    int a = r->a >> 3;
    sPolyRect = 1;
    ge_gx1(GX_POLYGON_ATTR, poly_fmt(GE_CULL_NONE, a ? a : 1));
    sPolyRect = 0;
    ge_gx1(GX_BEGIN_VTXS, GL_QUAD);
    /* clip coordinates at depth W = r->z (W-buffer), hijacked as in triangle(). The GE maps x to
     * floor((X + W) * 128 / W) and y to floor((W - Y) * 96 / W): X = ceil(x * W / 128) - W lands exactly on
     * pixel x for any W > 128 */
    int32_t w = r->z;
    int32_t x0 = (int32_t)(((int64_t)r->x0 * w + 127) / 128) - w, x1 = (int32_t)(((int64_t)r->x1 * w + 127) / 128) - w;
    int32_t y0 = w - (int32_t)(((int64_t)r->y0 * w + 95) / 96), y1 = w - (int32_t)(((int64_t)r->y1 * w + 95) / 96);
    ge_gx1(GX_MTX_MODE, GL_PROJECTION);
    /* ul, ll, lr, ur: counter-clockwise on screen */
    const int32_t c0[4] = {x0, y0, 0, w}, c1[4] = {x1, y0, 0, w}, c2[4] = {x0, y1, 0, w};
    if (ge_clip_basis(c0, c1, c2)) {
        ge_clip_vtx(r->r, r->g, r->b, r->s[0], r->t[0], 0, 0);
        ge_clip_vtx(r->r, r->g, r->b, r->s[2], r->t[2], 0, 1);
        ge_clip_vtx(r->r, r->g, r->b, r->s[3], r->t[3], 1, 1);
        ge_clip_vtx(r->r, r->g, r->b, r->s[1], r->t[1], 1, 0);
    } else {
        ge_vertex_clip(r->r, r->g, r->b, r->s[0], r->t[0], x0, y0, 0, w);
        ge_vertex_clip(r->r, r->g, r->b, r->s[2], r->t[2], x0, y1, 0, w);
        ge_vertex_clip(r->r, r->g, r->b, r->s[3], r->t[3], x1, y1, 0, w);
        ge_vertex_clip(r->r, r->g, r->b, r->s[1], r->t[1], x1, y0, 0, w);
    }
    ge_gx1(GX_MTX_POP, 1);
    ge_gx1(GX_MTX_MODE, GL_MODELVIEW);
    ge_gx1(GX_MTX_POP, 1);
    set_viewport(ctx, sVp[0], sVp[1], sVp[2], sVp[3]);
    ge_gx1(GX_POLYGON_ATTR, poly_fmt(sCull, sAlpha));
    ge_gx1(GX_BEGIN_VTXS, GL_TRIANGLES);
}

GE_COLD static void set_clear(void *ctx, uint8_t r, uint8_t g, uint8_t b) {
    (void)ctx;
    glClearColor(r >> 3, g >> 3, b >> 3, 31); /* applies from the next frame */
}

static const GeBackend sBackend = {
    .ctx = 0,
    .begin_frame = begin_frame,
    .end_frame = end_frame,
    .set_viewport = set_viewport,
    .load_projection = load_projection,
    .load_modelview = load_modelview,
    .set_poly = set_poly,
    .triangle = triangle,
    .tex_upload = tex_upload,
    .pal_upload = pal_upload,
    .bind_texture = bind_texture,
    .rect = rect,
    .set_clear = set_clear,
    .set_fog = set_fog,
    .set_poly_fog = set_poly_fog,
    .set_poly_equal = set_poly_equal,
    .upload_flush = upload_flush,
    .set_depth = set_depth,
};

const GeBackend *ge_nds_backend(void) {
    return &sBackend;
}
