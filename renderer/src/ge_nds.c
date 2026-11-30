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

#define QUEUE_MAX 256

static int sCull = GE_CULL_NONE, sAlpha = 31;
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

/* A translucent pixel is not drawn over one left by a translucent polygon with the same polygon ID (the DS
 * avoids double blending). The N64 blends layer over layer (text over a translucent window), so each state
 * change takes the next ID. */
static unsigned sPolyId;
/* POLYGON_ATTR bits libnds does not name. The N64 clips at the far plane and draws polygons of any size; the
 * DS by default hides a whole polygon that crosses the far plane (bit 12 = 0) and 1-dot polygons behind
 * DISP_1DOT_DEPTH (bit 13 = 0). */
#define POLY_FAR_CLIP (1 << 12)
#define POLY_1DOT_SHOW (1 << 13)
static int sPolyFog; /* POLY_FOG for the triangles that follow (set_poly_fog) */
static u32 poly_fmt(int mode, int alpha) {
    u32 cull = mode == GE_CULL_BACK ? POLY_CULL_BACK : mode == GE_CULL_FRONT ? POLY_CULL_FRONT : POLY_CULL_NONE;
    sPolyId = (sPolyId + 1) & 63;
    return POLY_ALPHA(alpha) | cull | POLY_ID(sPolyId) | POLY_FAR_CLIP | POLY_1DOT_SHOW | (sPolyFog ? POLY_FOG : 0);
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
    for (int i = 0; i < 16; i++) MATRIX_LOAD4x4 = m[i];
}

int ge_nds_vram_banks = 2; /* 2: A+B (256K), 4: A-D (512K; the sub screen must not use C) */

static void map_texture_banks(void) {
    vramSetBankA(VRAM_A_TEXTURE_SLOT0);
    vramSetBankB(VRAM_B_TEXTURE_SLOT1);
    if (ge_nds_vram_banks == 4) {
        vramSetBankC(VRAM_C_TEXTURE_SLOT2);
        vramSetBankD(VRAM_D_TEXTURE_SLOT3);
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

void ge_nds_init(void) {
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
    GFX_TEX_FORMAT = 0;
    GFX_PAL_FORMAT = 0;
}

void ge_nds_tex_sync(void) {
    if (sPalQueued) {
        vramSetBankE(VRAM_E_LCD);
        for (int i = 0; i < sPalQueued; i++) {
            DC_FlushRange(sPalQueue[i].data, sPalQueue[i].bytes);
            dmaCopyWords(3, sPalQueue[i].data, (u8 *)VRAM_E + sPalQueue[i].off, sPalQueue[i].bytes);
        }
        vramSetBankE(VRAM_E_TEX_PALETTE);
        sPalQueued = 0;
    }
    if (!sQueued) return;
    map_lcd_banks();
    for (int i = 0; i < sQueued; i++) {
        DC_FlushRange(sQueue[i].data, sQueue[i].bytes);
        dmaCopyWords(3, sQueue[i].data, (u8 *)VRAM_A + sQueue[i].off, sQueue[i].bytes);
    }
    map_texture_banks();
    sQueued = 0;
}

int ge_nds_queue_dropped(void) {
    return sQueueDropped;
}

static void begin_frame(void *ctx) {
    (void)ctx;
    glPolyFmt(poly_fmt(sCull, sAlpha));
    glBegin(GL_TRIANGLES);
}

/* per-frame GE usage: peak polygon and vertex RAM entries, frames over the 2048/6144 limit */
static unsigned sPolyPeak, sVtxPeak, sOverflows, sSyncLinePeak;

void ge_nds_ram_take(unsigned out[3]) {
    out[0] = sPolyPeak, out[1] = sVtxPeak, out[2] = sOverflows;
    sPolyPeak = sVtxPeak = sOverflows = 0;
}

unsigned ge_nds_sync_line_take(void) {
    unsigned l = sSyncLinePeak;
    sSyncLinePeak = 0;
    return l;
}

static void end_frame(void *ctx) {
    (void)ctx;
    glEnd();
    {
        unsigned p = GFX_POLYGON_RAM_USAGE, v = GFX_VERTEX_RAM_USAGE;
        if (p > sPolyPeak) sPolyPeak = p;
        if (v > sVtxPeak) sVtxPeak = v;
        if (GFX_CONTROL & (1 << 13)) { /* RAM overflow: the rest of the frame was dropped */
            sOverflows++;
            GFX_CONTROL |= 1 << 13; /* acknowledge */
        }
    }
    glFlush(GL_TRANS_MANUALSORT); /* translucent polygons in submission order, as the N64 paints them */
    fog_latch();
    swiWaitForVBlank();
    fog_apply();
    ge_nds_tex_sync();
    {
        /* the 3D engine starts rendering the swapped list in VBlank (line 215 on hardware): texture VRAM must
         * be mapped back by then */
        unsigned line = REG_VCOUNT;
        if (line > sSyncLinePeak) sSyncLinePeak = line;
    }
}

static void set_viewport(void *ctx, int x, int y, int w, int h) {
    (void)ctx;
    if (w <= 0 || h <= 0) return;
    sVp[0] = x, sVp[1] = y, sVp[2] = w, sVp[3] = h;
    /* DS viewport is (x1, y1, x2, y2) with y counted from the bottom. */
    glViewport(x, 192 - (y + h), x + w - 1, 191 - y);
}

static void load_projection(void *ctx, const int32_t m[16]) {
    (void)ctx;
    MATRIX_CONTROL = GL_PROJECTION;
    load4x4(m);
    MATRIX_CONTROL = GL_MODELVIEW;
}

static void load_modelview(void *ctx, const int32_t m[16]) {
    (void)ctx;
    MATRIX_CONTROL = GL_MODELVIEW;
    load4x4(m);
}

static void set_poly(void *ctx, int cull, int alpha31) {
    (void)ctx;
    sCull = cull;
    sAlpha = alpha31;
    /* Polygon attributes latch on the next BEGIN_VTXS. */
    glPolyFmt(poly_fmt(sCull, sAlpha));
    glBegin(GL_TRIANGLES);
}

static inline void vertex(const GeVtx *v) {
    glColor3b(v->r, v->g, v->b);
    glTexCoord2t16(v->s, v->t);
    glVertex3v16(v->x, v->y, v->z);
}

static void triangle(void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c) {
    (void)ctx;
    vertex(a);
    vertex(b);
    vertex(c);
}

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

static void bind_texture(void *ctx, const GeTex *t) {
    (void)ctx;
    if (!t) {
        GFX_TEX_FORMAT = 0;
    } else {
        u32 f = (t->vram_off >> 3) | ((u32)t->log_w << 20) | ((u32)t->log_h << 23) | ((u32)t->format << 26) |
                TEXGEN_TEXCOORD;
        if (t->repeat_s) f |= GL_TEXTURE_WRAP_S;
        if (t->repeat_t) f |= GL_TEXTURE_WRAP_T;
        if (t->mirror_s) f |= GL_TEXTURE_FLIP_S | GL_TEXTURE_WRAP_S;
        if (t->mirror_t) f |= GL_TEXTURE_FLIP_T | GL_TEXTURE_WRAP_T;
        if (t->color0_transparent) f |= GL_TEXTURE_COLOR0_TRANSPARENT;
        GFX_TEX_FORMAT = f;
        GFX_PAL_FORMAT = t->pal_off >> 4;
    }
    glBegin(GL_TRIANGLES);
}

/* debug: log the rects of one frame (DSi game build provides dsi_log) */
extern void dsi_print(const char *s) __attribute__((weak));
int ge_nds_dump_rects;

/* Screen quad in NDC with identity matrices over the full screen. */
static void rect(void *ctx, const GeRect *r) {
    (void)ctx;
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
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glViewport(0, 0, 255, 191);
    int a = r->a >> 3;
    glPolyFmt(poly_fmt(GE_CULL_NONE, a ? a : 1));
    glBegin(GL_QUAD);
    glColor3b(r->r, r->g, r->b);
    int16_t x0 = (int16_t)(r->x0 * 32 - 4096), x1 = (int16_t)(r->x1 * 32 - 4096);
    int16_t y0 = (int16_t)(4096 - r->y0 * 8192 / 192), y1 = (int16_t)(4096 - r->y1 * 8192 / 192);
    /* ul, ll, lr, ur: counter-clockwise on screen */
    glTexCoord2t16(r->s[0], r->t[0]);
    glVertex3v16(x0, y0, r->z);
    glTexCoord2t16(r->s[2], r->t[2]);
    glVertex3v16(x0, y1, r->z);
    glTexCoord2t16(r->s[3], r->t[3]);
    glVertex3v16(x1, y1, r->z);
    glTexCoord2t16(r->s[1], r->t[1]);
    glVertex3v16(x1, y0, r->z);
    glEnd();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix(1);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix(1);
    set_viewport(ctx, sVp[0], sVp[1], sVp[2], sVp[3]);
    glPolyFmt(poly_fmt(sCull, sAlpha));
    glBegin(GL_TRIANGLES);
}

static void set_clear(void *ctx, uint8_t r, uint8_t g, uint8_t b) {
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
};

const GeBackend *ge_nds_backend(void) {
    return &sBackend;
}
