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

/* GE model matrix in 20.12: rows 0-2 also carry the 4096 vertex scale
 * (raw s16 vertices are sent as v16), so they are s15.16 << 8 saturated;
 * row 3 (translation) is s15.16 >> 4. */
void mtx_ge_model(const int32_t m[16], int32_t out[16]);

/* GE projection matrix in 20.12: s15.16 >> 4. */
void mtx_ge_proj(const int32_t m[16], int32_t out[16]);

#endif
