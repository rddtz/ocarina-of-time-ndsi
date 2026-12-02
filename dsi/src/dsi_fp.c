/* Soft-float helpers for the game, from ITCM, in place of libgcc's (Makefile: the libgcc copies' own symbols
 * are made weak). The devkitARM libgcc is the ARMv4T build. */

/* int -> float: libgcc finds the leading bit by a binary search over a 64-bit path; the ARM946E-S has CLZ.
 * Correctly rounded (to nearest, ties to even), the same bits as libgcc for every input (checked over all 2^32
 * values on the host). */
__attribute__((naked, target("arm"))) void __aeabi_i2f(void) {
    __asm__ volatile(
        ".global __floatsisf\n"
        ".type __floatsisf, %function\n"
        "__floatsisf:\n"
        "ands r3, r0, #0x80000000\n"
        "rsbmi r0, r0, #0\n"
        "b __dsi_u2f_common\n");
}

__attribute__((naked, target("arm"))) void __aeabi_ui2f(void) {
    __asm__ volatile(
        ".global __floatunsisf\n"
        ".type __floatunsisf, %function\n"
        "__floatunsisf:\n"
        "mov r3, #0\n"
        ".global __dsi_u2f_common\n"
        "__dsi_u2f_common:\n"
        "cmp r0, #0\n"
        "bxeq lr\n"               /* 0 -> +0.0 */
        "clz r2, r0\n"
        "mov r0, r0, lsl r2\n"    /* leading bit at 31 */
        "rsb r2, r2, #157\n"      /* biased exponent - 1: the leading bit adds the 1 */
        "add r3, r3, r2, lsl #23\n"
        "movs r1, r0, lsl #24\n"  /* the 8 bits below the 24-bit mantissa */
        "add r0, r3, r0, lsr #8\n"
        "bxeq lr\n"               /* exact */
        "cmp r1, #0x80000000\n"
        "bxlo lr\n"               /* below half: down */
        "addhi r0, r0, #1\n"      /* above half: up (a mantissa carry moves into the exponent) */
        "bxhi lr\n"
        "and r1, r0, #1\n"        /* half: to even */
        "add r0, r0, r1\n"
        "bx lr\n");
}

/* float comparisons, 1 or 0; any NaN gives 0. libgcc goes through __aeabi_cfcmpeq and __cmpsf2 with two calls and
 * stack traffic. Here: a NaN test, the +-0 case, then the bits made two's-complement ordered (a negative x as
 * x ^ 0x7fffffff) and compared signed. Checked against the host's comparisons (special values and 10^9 pairs). */
#define FCMP_HEAD \
    "mov r2, r0, lsl #1\n" \
    "mov r3, r1, lsl #1\n" \
    "cmp r2, #0xff000000\n" \
    "cmpls r3, #0xff000000\n" \
    "movhi r0, #0\n" \
    "bxhi lr\n"              /* unordered */ \
    "orrs ip, r2, r3\n"
#define FCMP_ORDER \
    "mov ip, r0, asr #31\n" \
    "eor r0, r0, ip, lsr #1\n" \
    "mov ip, r1, asr #31\n" \
    "eor r1, r1, ip, lsr #1\n" \
    "cmp r0, r1\n"

__attribute__((naked, target("arm"))) int __aeabi_fcmpeq(float a, float b) {
    __asm__ volatile(FCMP_HEAD
                     "cmpne r0, r1\n"    /* both zero, or the same bits */
                     "moveq r0, #1\n"
                     "movne r0, #0\n"
                     "bx lr\n");
}

__attribute__((naked, target("arm"))) int __aeabi_fcmplt(float a, float b) {
    __asm__ volatile(FCMP_HEAD
                     "moveq r0, #0\n"
                     "bxeq lr\n" FCMP_ORDER
                     "movlt r0, #1\n"
                     "movge r0, #0\n"
                     "bx lr\n");
}

__attribute__((naked, target("arm"))) int __aeabi_fcmple(float a, float b) {
    __asm__ volatile(FCMP_HEAD
                     "moveq r0, #1\n"
                     "bxeq lr\n" FCMP_ORDER
                     "movle r0, #1\n"
                     "movgt r0, #0\n"
                     "bx lr\n");
}

__attribute__((naked, target("arm"))) int __aeabi_fcmpge(float a, float b) {
    __asm__ volatile(FCMP_HEAD
                     "moveq r0, #1\n"
                     "bxeq lr\n" FCMP_ORDER
                     "movge r0, #1\n"
                     "movlt r0, #0\n"
                     "bx lr\n");
}

__attribute__((naked, target("arm"))) int __aeabi_fcmpgt(float a, float b) {
    __asm__ volatile(FCMP_HEAD
                     "moveq r0, #0\n"
                     "bxeq lr\n" FCMP_ORDER
                     "movgt r0, #1\n"
                     "movle r0, #0\n"
                     "bx lr\n");
}
