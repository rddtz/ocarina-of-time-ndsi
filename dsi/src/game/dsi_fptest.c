/* Bit-exactness self-test of the game's float shortcuts (game/port/include/port_softfloat.h) against the libgcc
 * soft-float calls they replace, on the DSi itself. Build with GAME_EXTRA=-DDSI_FP_SELFTEST: dsi_gfx.c runs it
 * at the first stats page and logs "FPTEST <name> bad" (mismatches, 0 = pass) and "FPTEST <name> n" (inputs
 * checked) on every page. */
#ifdef DSI_FP_SELFTEST
#include "ultra64.h"
#include "port_softfloat.h"
#include "libc/math.h"

f32 Math_SinS(s16 angle);
f32 Math_CosS(s16 angle);
s16 sins(u16 angle);
s16 coss(u16 angle);

extern void PortDbgX(const char *label, unsigned val);

typedef union {
    f32 f;
    u32 u;
} FpBits;

#define FP_NTEST 5
static const char* const sName[FP_NTEST][2] = { { "FPTEST ftofix bad", "FPTEST ftofix n" },
                                                { "FPTEST ltkey bad", "FPTEST ltkey n" },
                                                { "FPTEST sqbound bad", "FPTEST sqbound n" },
                                                { "FPTEST sincos bad", "FPTEST sincos n" },
                                                { "FPTEST arith bad", "FPTEST arith n" } };
static u32 sRes[FP_NTEST][2];

/* a few low mantissa bits that vary between samples */
static u32 fp_mix(u32 i) {
    i ^= i >> 7;
    i *= 0x9E3779B1u;
    return i >> 23;
}

/* libgcc reference: the calls are made at run time (volatile operands) */
static s32 ref_ftofix32(u32 b) {
    volatile FpBits v;
    volatile f32 k = 65536.0f;
    v.u = b;
    return (s32)(v.f * k);
}

static void test_ftofix32(void) {
    u32 bad = 0, n = 0, se, i;
    /* every sign and exponent, 2^14 mantissas each (top bits stepped, low bits mixed), plus the edges */
    for (se = 0; se < 512; se++) {
        for (i = 0; i < (1u << 14); i++) {
            u32 m = (i << 9) | (fp_mix(i + se) & 0x1FF);
            u32 b = (se << 23) | m;
            bad += Port_FToFix32(b) != ref_ftofix32(b);
            n++;
        }
        {
            static const u32 edge[] = { 0, 1, 0x7FFFFF, 0x400000, 0x7FFFFE };
            for (i = 0; i < 5; i++) {
                u32 b = (se << 23) | edge[i];
                bad += Port_FToFix32(b) != ref_ftofix32(b);
                n++;
            }
        }
    }
    sRes[0][0] = bad, sRes[0][1] = n;
}

/* x < (f32)s through the soft-float compare (volatile: done at run time) */
static int ref_lt(u32 b, s32 s) {
    volatile FpBits v;
    volatile s32 vs = s;
    v.u = b;
    return v.f < (f32)vs;
}

static void test_ltkey(void) {
    u32 bad = 0, n = 0, se, i, j;
    for (se = 0; se < 512; se++) {
        for (i = 0; i < (1u << 12); i++) {
            u32 b = (se << 23) | (i << 11) | (fp_mix(i ^ se) & 0x7FF);
            s32 k = Port_FLtKeyS16(b);
            s32 c[6];
            c[0] = -32768, c[1] = 32767, c[2] = 0;
            c[3] = k - 1, c[4] = k, c[5] = k + 1;
            for (j = 0; j < 6; j++) {
                s32 s = c[j] < -32768 ? -32768 : c[j] > 32767 ? 32767 : c[j];
                bad += ref_lt(b, s) != (k < s);
                n++;
            }
        }
    }
    sRes[1][0] = bad, sRes[1][1] = n;
}

/* the square-test bounds (Port_SqLast) against the float tests through libgcc, at and around each bound and at
 * random m, for centers and radii from game-like ranges and from any bits */
static int ref_sub_le(s32 m, u32 rb, u32 ab) {
    volatile FpBits r, a;
    volatile s32 vm = m;
    r.u = rb, a.u = ab;
    return ((f32)vm - r.f) <= a.f;
}

static int ref_add_ge(s32 m, u32 rb, u32 ab) {
    volatile FpBits r, a;
    volatile s32 vm = m;
    r.u = rb, a.u = ab;
    return ((f32)vm + r.f) >= a.f;
}

static void test_sqbound(void) {
    u32 bad = 0, n = 0, i, j, seed = 0x2545F491;
    for (i = 0; i < 200000; i++) {
        FpBits a, r;
        s32 t1, t2;
        seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
        if (i & 1) {
            a.u = seed; /* any bits */
        } else {
            a.f = (f32)((s32)(seed % 80001) - 40000) + (f32)(seed >> 20) / 4096.0f;
        }
        seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
        if ((i & 7) == 7) {
            r.u = seed;
        } else {
            r.f = (f32)(seed % 20000) / 64.0f;
        }
        t1 = Port_SqLast(true, a.f, r.f);
        t2 = Port_SqLast(false, a.f, r.f) + 1;
        for (j = 0; j < 7; j++) {
            s32 m = j < 3 ? t1 - 1 + (s32)j : j < 6 ? t2 - 4 + (s32)j : (s32)(seed & 0xFFFF) - 32768;
            if (m < -32768 || m > 32767) {
                continue;
            }
            bad += ref_sub_le(m, r.u, a.u) != (m <= t1);
            bad += ref_add_ge(m, r.u, a.u) != (m >= t2);
            n += 2;
        }
    }
    sRes[2][0] = bad, sRes[2][1] = n;
}

/* Math_SinS/Math_CosS (float table) against the stock sins/coss * SHT_MINV, all 65536 angles */
static void test_sincos(void) {
    u32 bad = 0, n = 0, i;
    for (i = 0; i < 0x10000; i++) {
        volatile f32 k = SHT_MINV;
        FpBits a, b;
        a.f = Math_SinS((s16)i);
        b.f = sins((u16)i) * k;
        bad += a.u != b.u;
        a.f = Math_CosS((s16)i);
        b.f = coss((u16)i) * k;
        bad += a.u != b.u;
        n += 2;
    }
    sRes[3][0] = bad, sRes[3][1] = n;
}

/* add, subtract, multiply, divide (dsi_fparith.s) against libgcc's: game-like values, close and opposite pairs (ties,
 * cancellation), small and large exponents, any bits, zeros */
u32 __gcc_fadd(u32 a, u32 b);
u32 __gcc_fsub(u32 a, u32 b);
u32 __gcc_fmul(u32 a, u32 b);
u32 __gcc_fdiv(u32 a, u32 b);
u32 __aeabi_fadd(u32 a, u32 b);
u32 __aeabi_fsub(u32 a, u32 b);
u32 __aeabi_fmul(u32 a, u32 b);
u32 __aeabi_fdiv(u32 a, u32 b);

static u32 sFpSeed = 0x2545F491;
static u32 fp_rand(void) {
    sFpSeed ^= sFpSeed << 13, sFpSeed ^= sFpSeed >> 17, sFpSeed ^= sFpSeed << 5;
    return sFpSeed;
}

static u32 fp_operand(u32 other) {
    u32 r = fp_rand(), q = fp_rand();
    switch (q >> 29) {
        case 0:
            return r;
        case 1:
            return (other ^ 0x80000000u) + (q % 17) - 8;
        case 2:
            return (other & 0x7F800000u) + (r & 0x807FFFFFu) + (((q % 5) - 2) << 23);
        case 3:
            return (r & 0x80000000u) | ((120 + q % 16) << 23) | ((r & 0x7FF) << (q >> 8) % 13);
        case 4:
            return (r & 0x807FFFFFu) | ((q % 40) << 23);
        case 5:
            return (r & 0x807FFFFFu) | ((215 + q % 41) << 23);
        case 6:
            return (q & 1) ? r & 0x80000000u : (other & 0x7F800000u) | (r & 0x80000000u);
        default:
            return (r & 0x807FFFFFu) | ((100 + q % 56) << 23);
    }
}

static void test_arith(void) {
    u32 bad = 0, n = 0, i;
    for (i = 0; i < 1000000; i++) {
        u32 a = fp_operand(0x3F800000), b = fp_operand(a);
        bad += __aeabi_fadd(a, b) != __gcc_fadd(a, b);
        bad += __aeabi_fsub(b, a) != __gcc_fsub(b, a);
        bad += __aeabi_fmul(a, b) != __gcc_fmul(a, b);
        bad += __aeabi_fdiv(a, b) != __gcc_fdiv(a, b);
        n += 4;
    }
    sRes[4][0] = bad, sRes[4][1] = n;
}

/* run once (first call), then log the results: on every stats page, so the ring log keeps them */
void dsi_fp_selftest(void) {
    static int sDone;
    int k;
    if (!sDone) {
        sDone = 1;
        test_ftofix32();
        test_ltkey();
        test_sqbound();
        test_sincos();
        test_arith();
    }
    for (k = 0; k < FP_NTEST; k++) {
        PortDbgX(sName[k][0], sRes[k][0]);
        PortDbgX(sName[k][1], sRes[k][1]);
    }
}
#endif
