/* sqrtf on the ARM9 square root unit (64-bit integer root, ~13 cycles) instead of newlib's bit-by-bit soft-float
 * loop; the game calls it for every distance and normalization. The result is the root truncated to 24 bits and
 * rounded, within one unit in the last place of the exact root. Linked before libm, so this definition wins. */
#include <nds.h>

typedef union {
    float f;
    u32 u;
} FBits;

__attribute__((target("arm"))) static float sqrtf_unit(float x) {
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

/* Memo of the last roots by input bits: the collision code takes the root of the same polygon normals many times a
 * frame (Math3D_DistPlaneToPos, BgCheck_SphVsStaticWall), and the unit plus its IRQ guard costs far more than a
 * lookup. The result is a function of the input bits alone, so a hit gives the same bits as the unit. An entry is
 * {input, root} read and written by one LDRD/STRD: an interrupt between two halves cannot pair a root with the
 * wrong input. The zeroed table is valid: sqrtf(+0) = +0. */
#define SQRTF_MEMO_BITS 10
static u64 sSqrtfMemo[1 << SQRTF_MEMO_BITS] __attribute__((aligned(8)));

__attribute__((target("arm"))) float sqrtf(float x) {
    FBits v = {.f = x};
    u32 b = v.u;
    u64* e = &sSqrtfMemo[(b ^ (b >> SQRTF_MEMO_BITS) ^ (b >> (2 * SQRTF_MEMO_BITS))) & ((1 << SQRTF_MEMO_BITS) - 1)];
    register u32 k __asm__("r2");
    register u32 r __asm__("r3");
    __asm__ volatile("ldrd r2, r3, [%2]" : "=r"(k), "=r"(r) : "r"(e) : "memory");
    if (k == b) {
        v.u = r;
        return v.f;
    }
    v.f = sqrtf_unit(x);
    k = b;
    r = v.u;
    __asm__ volatile("strd r2, r3, [%0]" : : "r"(e), "r"(k), "r"(r) : "memory");
    return v.f;
}
