#ifndef MTX_CONVERT_H
#define MTX_CONVERT_H

#include <stdint.h>

/*
 * words: the 64-byte N64 Mtx read as 16 native 32-bit words, exactly as
 * guMtxF2L stores it (8 words of packed integer halves, then 8 of fractions).
 * out: 20.12 fixed point, out[i*4+j] = row i, column j (row-vector order).
 */
void mtx_n64_to_ds(const uint32_t words[16], int32_t out[16]);

/* Multiply rows 0-2 by 4096 with saturation: vertices are sent to the GE as
 * raw s16 in v16 (4.12) format, so the 1/4096 is folded into the model. */
void mtx_scale_model(int32_t m[16]);

/* out = a * b in 20.12 (row-vector order: apply a, then b). */
void mtx_mul(const int32_t a[16], const int32_t b[16], int32_t out[16]);

#endif
