/* sqrtf on the ARM9 square root unit (64-bit integer root, ~13 cycles) instead of newlib's bit-by-bit soft-float
 * loop; the game calls it for every distance and normalization. The result is the root truncated to 24 bits and
 * rounded, within one unit in the last place of the exact root. Linked before libm, so this definition wins. */
#include <nds.h>

typedef union {
    float f;
    u32 u;
} FBits;

__attribute__((target("arm"))) float sqrtf(float x) {
    FBits v = {.f = x};
    u32 b = v.u;
    if (b & 0x80000000u) {
        if (!(b & 0x7FFFFFFFu)) return x; /* -0 */
        v.u = 0x7FC00000u;                /* negative: NaN, as the N64 FPU gives */
        return v.f;
    }
    u32 e = b >> 23;
    if (e == 0xFF) return x; /* inf, NaN */
    if (e == 0) return 0.0f; /* zero and denormals */
    u32 m = (b & 0x7FFFFFu) | 0x800000u; /* x = m * 2^k */
    s32 k = (s32)e - 150;
    if (k & 1) m <<= 1, k -= 1;
    /* sqrt(m * 2^38) * 2^((k - 38) / 2), m * 2^38 in [2^61, 2^64) */
    int irq = enterCriticalSection();
    REG_SQRTCNT = SQRT_64;
    REG_SQRT_PARAM = (u64)m << 38;
    while (REG_SQRTCNT & SQRT_BUSY) {
    }
    u32 r = REG_SQRT_RESULT;
    leaveCriticalSection(irq);
    u32 p = 31 - __builtin_clz(r); /* 30 or 31 */
    u32 mant = (r + (1u << (p - 24))) >> (p - 23);
    if (mant >> 24) mant >>= 1, p++;
    s32 exp = (s32)p + (k - 38) / 2 + 127;
    v.u = (u32)exp << 23 | (mant & 0x7FFFFFu);
    return v.f;
}
