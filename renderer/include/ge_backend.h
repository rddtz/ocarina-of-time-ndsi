#ifndef GE_BACKEND_H
#define GE_BACKEND_H

#include <stdint.h>

enum { GE_CULL_NONE = 0, GE_CULL_FRONT = 1, GE_CULL_BACK = 2 };

/* Depth of the triangles that follow (set_depth). The GE depth-buffers clip W (20.12, below 4096.0).
 * GAME: as the game's matrices project them. DECAL: pulled toward the camera (same screen position).
 * FLAT: every vertex at W = d, a draw-order layer (texture mapping turns affine).
 * FAR: the triangle scaled so its farthest vertex sits at W = d (perspective kept). */
enum { GE_DEPTH_GAME = 0, GE_DEPTH_DECAL, GE_DEPTH_FLAT, GE_DEPTH_FAR,
       GE_DEPTH_SKY }; /* SKY: d = ge_nds_sky_scale's (SKY_DIRECT) */

/* Final vertex handed to a backend: model-space s16 position, texture
 * coordinates as in the N64 vertex, color after lighting. Word aligned, (x, y), (s, t) and (r, g, b, a) each one
 * word: the DS backend sends them with word loads. */
typedef struct {
    int16_t x, y;
    int16_t s, t;
    uint8_t r, g, b, a;
    int16_t z;
} __attribute__((aligned(4))) GeVtx;

/* A texture resident in texture VRAM. format: GE_TEX_* (tex_pack.h), size 8 << log. */
typedef struct {
    uint32_t vram_off;
    uint8_t format, log_w, log_h;
    uint8_t repeat_s, repeat_t, mirror_s, mirror_t;
    uint8_t color0_transparent; /* palette formats: index 0 is see-through */
    uint32_t pal_off;           /* palette VRAM byte offset (16-byte aligned); 0 = the A5I3 gray palette */
#define GE_PAL_A5I3_WHITE 16u   /* A5I3 palette of 8 whites: the texture gives alpha only */
} GeTex;

/* Screen-space rectangle, drawn over the 3D with the current texture binding. */
typedef struct {
    int16_t x0, y0, x1, y1; /* DS pixels, x1/y1 exclusive */
    int16_t s[4], t[4];     /* t16 at corners ul, ur, ll, lr */
    uint8_t r, g, b, a;
    int32_t z;              /* depth: clip W in 20.12 (W-buffer), the draw-order layer */
} GeRect;

/* Depth fog for the frame, DS register layout: depth is 15-bit (clip W in 20.12 >> 9 in W-buffer mode),
 * table entry i applies at offset + (i + 1) * (0x400 >> shift), density 0..127 (127 = fog color). */
typedef struct {
    uint8_t r, g, b, a; /* fog color, 8-bit */
    uint16_t offset;
    uint8_t shift;
    uint8_t table[32];
} GeFog;

typedef struct GeBackend {
    void *ctx;
    void (*begin_frame)(void *ctx);
    void (*end_frame)(void *ctx);
    void (*set_viewport)(void *ctx, int x, int y, int w, int h); /* DS pixels, 256x192 */
    void (*load_projection)(void *ctx, const int32_t m[16]);      /* 20.12, m[i*4+j] = row i, col j */
    void (*load_modelview)(void *ctx, const int32_t m[16]);       /* 20.12, model scale folded in */
    void (*set_poly)(void *ctx, int cull, int alpha31);           /* GE_CULL_*, alpha 1..31 */
    void (*triangle)(void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c);
    /* data stays valid until the next frame; the copy may wait for VBlank */
    void (*tex_upload)(void *ctx, uint32_t vram_off, const void *data, uint32_t bytes);
    void (*pal_upload)(void *ctx, uint32_t pal_off, const void *data, uint32_t bytes); /* same timing as tex_upload */
    void (*bind_texture)(void *ctx, const GeTex *t); /* NULL = untextured */
    void (*rect)(void *ctx, const GeRect *r);
    void (*set_clear)(void *ctx, uint8_t r, uint8_t g, uint8_t b); /* optional: screen clear color */
    /* optional fog: set_fog gives the frame's fog (NULL: none this frame), set_poly_fog the fog flag the
     * next set_poly latches */
    void (*set_fog)(void *ctx, const GeFog *f);
    void (*set_poly_fog)(void *ctx, int on);
    void (*set_depth)(void *ctx, int mode, int32_t d); /* optional: GE_DEPTH_*, d = clip W in 20.12 */
    /* optional: the next set_poly latches "depth equal" (draw only over the same depth: a second texture
     * pass over the first) */
    void (*set_poly_equal)(void *ctx, int on);
    /* optional: copy the uploads given so far now, over as many VBlanks as it takes; their data is free after it */
    void (*upload_flush)(void *ctx);
} GeBackend;

#endif
