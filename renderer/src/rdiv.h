#ifndef RDIV_H
#define RDIV_H
/* Several divisions by one denominator, exactly as libnds div64 gives them (truncated toward zero, the low 32 bits of
 * the quotient), with one hardware division instead of one each: r = floor(2^62 / |d|), then per numerator
 * q = floor(|n| * r / 2^62), which is at most 2 below the quotient for |n| < 2^63, and a correction. */
#include <stdint.h>
#ifdef ARM9
#include <nds.h>
#endif

typedef struct {
    uint64_t r;
    uint32_t d;
    uint32_t neg;
} RDiv;

/* d != 0 */
static inline void rdiv_init(RDiv *k, int32_t d) {
    k->neg = d < 0;
    k->d = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;
#ifdef ARM9
    REG_DIVCNT = DIV_64_64;
    while (REG_DIVCNT & DIV_BUSY) {}
    REG_DIV_NUMER = (int64_t)1 << 62;
    REG_DIV_DENOM = (int64_t)k->d;
    while (REG_DIVCNT & DIV_BUSY) {}
    k->r = (uint64_t)REG_DIV_RESULT;
#else
    k->r = ((uint64_t)1 << 62) / k->d;
#endif
}

static inline int32_t rdiv_q(const RDiv *k, int64_t n) {
    int neg = n < 0;
    uint64_t a = neg ? 0 - (uint64_t)n : (uint64_t)n, r = k->r;
    uint32_t a0 = (uint32_t)a, a1 = (uint32_t)(a >> 32), r0 = (uint32_t)r, r1 = (uint32_t)(r >> 32);
    uint64_t p01 = (uint64_t)a0 * r1, p10 = (uint64_t)a1 * r0;
    uint64_t mid = (((uint64_t)a0 * r0) >> 32) + (uint32_t)p01 + (uint32_t)p10; /* product bits 32 and up */
    uint64_t hi = (uint64_t)a1 * r1 + (p01 >> 32) + (p10 >> 32) + (mid >> 32); /* bits 64 and up */
    uint64_t q = hi << 2 | (uint32_t)mid >> 30;
    uint64_t rem = a - q * k->d;
    while (rem >= k->d) q++, rem -= k->d;
    uint32_t q32 = (uint32_t)q;
    return (int32_t)((uint32_t)(neg ^ (int)k->neg) ? 0u - q32 : q32);
}

#endif
