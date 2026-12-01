/* memcpy for the ARM9: ARM code, 32-byte blocks of word loads and stores (ldm/stm) when source and destination
 * share their word alignment, halfwords when they share it only to 2 bytes. newlib's generic version copies byte
 * by byte in the mixed case, which ROM-cache, audio and texture copies hit all the time. Linked before libc. */
#include <stddef.h>
#include <stdint.h>

__attribute__((target("arm"), optimize("O2", "no-tree-loop-distribute-patterns"))) void *memcpy(
    void *__restrict dst, const void *__restrict src, size_t n) {
    uint8_t *d = dst;
    const uint8_t *s = src;
    if (n >= 16 && !(((uintptr_t)d ^ (uintptr_t)s) & 3)) {
        while ((uintptr_t)d & 3) *d++ = *s++, n--;
        uint32_t *dw = (uint32_t *)d;
        const uint32_t *sw = (const uint32_t *)s;
        while (n >= 32) {
            __asm__ volatile("ldmia %1!, {r3, r4, r5, r6, r7, r8, r9, r12}\n\t"
                             "stmia %0!, {r3, r4, r5, r6, r7, r8, r9, r12}"
                             : "+r"(dw), "+r"(sw)
                             :
                             : "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r12", "memory");
            n -= 32;
        }
        while (n >= 4) *dw++ = *sw++, n -= 4;
        d = (uint8_t *)dw, s = (const uint8_t *)sw;
    } else if (n >= 16 && !(((uintptr_t)d ^ (uintptr_t)s) & 1)) {
        if ((uintptr_t)d & 1) *d++ = *s++, n--;
        uint16_t *dh = (uint16_t *)d;
        const uint16_t *sh = (const uint16_t *)s;
        while (n >= 8) {
            uint16_t a = sh[0], b = sh[1], c = sh[2], e = sh[3];
            dh[0] = a, dh[1] = b, dh[2] = c, dh[3] = e;
            dh += 4, sh += 4, n -= 8;
        }
        while (n >= 2) *dh++ = *sh++, n -= 2;
        d = (uint8_t *)dh, s = (const uint8_t *)sh;
    }
    while (n--) *d++ = *s++;
    return dst;
}
