/* int -> float conversions for the game's soft-float code, from ITCM (Makefile: the libgcc copies' own
 * __aeabi_i2f / __aeabi_ui2f are made weak). The devkitARM libgcc is the ARMv4T build: it finds the leading
 * bit by a binary search over a 64-bit path; the ARM946E-S has CLZ. Correctly rounded (to nearest, ties to
 * even), the same bits as libgcc for every input (checked over all 2^32 values on the host). */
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
