#ifndef MTX_CONVERT_H
#define MTX_CONVERT_H

#include <stdint.h>

/*
 * words: the 64-byte N64 Mtx read as 16 native 32-bit words, exactly as
 * guMtxF2L stores it (8 words of packed integer halves, then 8 of fractions).
 * out: s15.16, out[i*4+j] = row i, column j (row-vector order).
 * The decoder keeps its matrices in s15.16 and converts only for the GE.
 */
void mtx_n64_read(const uint32_t words[16], int32_t out[16]);

/* out = a * b in s15.16 with saturation (row-vector order: a, then b). */
void mtx_mul(const int32_t a[16], const int32_t b[16], int32_t out[16]);

/* Raw s16 vertices are sent as v16 (1/4096 scale). The GE truncates clip W to 24 bits (20.12, below
 * 4096.0): with N64 clip units (W up to zFar = 12800) far vertices wrapped into huge spikes. The whole
 * model matrix is scaled down by 1 << MTX_GE_CLIP_SHIFT, a homogeneous scale (x/w, y/w, z/w unchanged).
 * W-buffer depth layout (rsp_decode.c next_layer): the world sits at W < 800 (zFar / 16), backgrounds
 * drawn before it above, overlays below the near plane (W 0.625, zNear 10 / 16). */
#define MTX_GE_VTX_SHIFT 12
#define MTX_GE_CLIP_SHIFT 4

/* GE model matrix in 20.12: rows 0-2 carry the vertex scale and the clip scale (s15.16 << 4,
 * saturated); row 3 (translation and w) only the clip scale (s15.16 >> 8, rounded). */
void mtx_ge_model(const int32_t m[16], int32_t out[16]);

/* GE projection matrix in 20.12: s15.16 >> 4. */
void mtx_ge_proj(const int32_t m[16], int32_t out[16]);

#endif
