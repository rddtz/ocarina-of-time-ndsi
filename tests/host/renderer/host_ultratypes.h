/*
 * Host-only replacement for game/include/ultra64/ultratypes.h.
 * The decomp uses long for s32/u32, which is 64-bit on macOS arm64.
 * Force-included (-include) so its guard wins over the decomp header.
 */
#ifndef ULTRA64_ULTRATYPES_H
#define ULTRA64_ULTRATYPES_H

#include <stdint.h>

typedef int8_t s8;
typedef uint8_t u8;
typedef int16_t s16;
typedef uint16_t u16;
typedef int32_t s32;
typedef uint32_t u32;
typedef int64_t s64;
typedef uint64_t u64;
typedef volatile u8 vu8;
typedef volatile u16 vu16;
typedef volatile u32 vu32;
typedef volatile u64 vu64;
typedef volatile s8 vs8;
typedef volatile s16 vs16;
typedef volatile s32 vs32;
typedef volatile s64 vs64;
typedef float f32;
typedef double f64;
typedef float MtxF_t[4][4];

#endif
