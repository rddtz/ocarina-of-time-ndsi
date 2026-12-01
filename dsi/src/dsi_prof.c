/* PC-sampling profiler (debug builds with -DDSI_PROF): TIMER1 interrupts at ~2 kHz, the handler reads the
 * interrupted PC from calico's IRQ frame ({r0-r3, ip, lr} pushed by __arm_excpt_irq, lr = PC) and counts it in
 * 256-byte buckets over main RAM. dsi_prof_report() prints the hottest buckets on the bottom screen; map them to
 * functions with the link map (dsi/build/oot.map) or arm-none-eabi-addr2line -f -e dsi/oot.elf. */
#ifdef DSI_PROF
#include <nds.h>
#include <stdio.h>
#include <string.h>

#define PROF_BASE 0x02000000u
#define PROF_SPAN 0x00800000u /* 8 MB: the ARM9 and ARM9i binaries */
#define PROF_SHIFT 8
#define PROF_N (PROF_SPAN >> PROF_SHIFT)

#ifndef DSI_PROF_PAGES
#define DSI_PROF_PAGES 3
#endif
unsigned short gProfBucket[PROF_N];
unsigned short gProfItcmB[512]; /* ITCM 0x01ff8000-0x01ffffff in 64-byte buckets */
unsigned short gProfLr[PROF_N]; /* samples in ITCM (soft-float, renderer): the caller's return address, as gProfBucket */
unsigned gProfOther, gProfItcm, gProfTotal;
volatile int gProfOn;

__attribute__((naked, target("arm"))) static void prof_irq(void) {
    __asm__ volatile(
        "ldr r0, [sp, #20]\n"      /* interrupted PC */
        "ldr r1, =gProfOn\n"
        "ldr r1, [r1]\n"
        "cmp r1, #0\n"
        "bxeq lr\n"
        "ldr r1, =gProfTotal\n"
        "ldr r2, [r1]\n"
        "add r2, r2, #1\n"
        "str r2, [r1]\n"
        "sub r1, r0, #0x02000000\n"
        "cmp r1, #0x00800000\n"
        "bhs 1f\n"
        "ldr r2, =gProfBucket\n"
        "mov r1, r1, lsr #8\n"
        "add r2, r2, r1, lsl #1\n"
        "ldrh r3, [r2]\n"
        "add r3, r3, #1\n"
        "strh r3, [r2]\n"
        "bx lr\n"
        "1:\n"
        "sub r1, r0, #0x01000000\n"
        "cmp r1, #0x01000000\n"   /* ITCM mirror range 0x01000000-0x01ffffff */
        "ldrhs r1, =gProfOther\n"
        "bhs 2f\n"
        "mov r1, r0, lsl #17\n"   /* offset in the 32K ITCM */
        "mov r1, r1, lsr #23\n"   /* / 64 */
        "ldr r2, =gProfItcmB\n"
        "add r2, r2, r1, lsl #1\n"
        "ldrh r3, [r2]\n"
        "add r3, r3, #1\n"
        "strh r3, [r2]\n"
        /* the interrupted thread's lr (system mode, banked away from IRQ mode): who called the ITCM code */
        "mrs r2, cpsr\n"
        "msr cpsr_c, #0xdf\n"     /* system mode, IRQs off */
        "mov r3, lr\n"
        "msr cpsr_c, r2\n"
        "sub r3, r3, #0x02000000\n"
        "cmp r3, #0x00800000\n"
        "bhs 3f\n"
        "ldr r2, =gProfLr\n"
        "mov r3, r3, lsr #8\n"
        "add r2, r2, r3, lsl #1\n"
        "ldrh r3, [r2]\n"
        "add r3, r3, #1\n"
        "strh r3, [r2]\n"
        "3:\n"
        "ldr r1, =gProfItcm\n"
        "2:\n"
        "ldr r2, [r1]\n"
        "add r2, r2, #1\n"
        "str r2, [r1]\n"
        "bx lr\n"
        ".ltorg\n");
}

void dsi_prof_start(void) {
    memset(gProfBucket, 0, sizeof gProfBucket);
    memset(gProfItcmB, 0, sizeof gProfItcmB);
    memset(gProfLr, 0, sizeof gProfLr);
    gProfOther = gProfItcm = gProfTotal = 0;
    TIMER_CR(1) = 0;
    TIMER_DATA(1) = (u16)(65536 - 262); /* 33.514 MHz / 64 / 262 = ~2 kHz */
    irqSet(IRQ_TIMER1, prof_irq);
    irqEnable(IRQ_TIMER1);
    TIMER_CR(1) = TIMER_ENABLE | TIMER_DIV_64 | TIMER_IRQ_REQ;
    gProfOn = 1;
}

void dsi_prof_stop(void) { gProfOn = 0; }

/* the hottest buckets, one per line: "address samples"; pages of `lines` alternate on each call */
void dsi_prof_report(int lines) {
    extern void dsi_print(const char *s);
    static unsigned short done[PROF_N / 16];
    static int page;
    char b[48];
    memset(done, 0, sizeof done);
    if (page == DSI_PROF_PAGES) { /* ITCM page */
        static unsigned char idone[512];
        memset(idone, 0, sizeof idone);
        for (int l = 0; l < lines; l++) {
            unsigned best = 0, bi = 0;
            for (unsigned i = 0; i < 512; i++)
                if (gProfItcmB[i] > best && !idone[i]) best = gProfItcmB[i], bi = i;
            if (!best) break;
            idone[bi] = 1;
            snprintf(b, sizeof b, "%08x %5u", 0x01ff8000u + (bi << 6), best);
            dsi_print(b);
        }
        snprintf(b, sizeof b, "p3 itcm %u", gProfItcm);
        dsi_print(b);
        page = DSI_PROF_PAGES + 1;
        return;
    }
    if (page == DSI_PROF_PAGES + 1) { /* callers of ITCM code */
        unsigned prev = 0, prevn = 0;
        for (int l = 0; l < 2 * lines; l++) {
            unsigned best = 0, bi = 0;
            for (unsigned i = 0; i < PROF_N; i++)
                if (gProfLr[i] > best && !(done[i >> 4] & (1u << (i & 15)))) best = gProfLr[i], bi = i;
            if (!best) break;
            done[bi >> 4] |= 1u << (bi & 15);
            if (!(l & 1)) {
                prev = bi, prevn = best;
                continue;
            }
            snprintf(b, sizeof b, "%06x %4u %06x %4u", (PROF_BASE + (prev << PROF_SHIFT)) & 0xFFFFFF, prevn,
                     (PROF_BASE + (bi << PROF_SHIFT)) & 0xFFFFFF, best);
            dsi_print(b);
        }
        dsi_print("lr callers of itcm");
        page = 0;
        return;
    }
    /* two buckets per line: "address samples address samples" */
    unsigned prev = 0, prevn = 0;
    for (int l = 0; l < 2 * lines * (page + 1); l++) {
        unsigned best = 0, bi = 0;
        for (unsigned i = 0; i < PROF_N; i++)
            if (gProfBucket[i] > best && !(done[i >> 4] & (1u << (i & 15)))) best = gProfBucket[i], bi = i;
        if (!best) break;
        done[bi >> 4] |= 1u << (bi & 15);
        if (l < 2 * lines * page) continue;
        if (!(l & 1)) {
            prev = bi, prevn = best;
            continue;
        }
        snprintf(b, sizeof b, "%06x %4u %06x %4u", (PROF_BASE + (prev << PROF_SHIFT)) & 0xFFFFFF, prevn,
                 (PROF_BASE + (bi << PROF_SHIFT)) & 0xFFFFFF, best);
        dsi_print(b);
    }
    snprintf(b, sizeof b, "p%d tot %u itcm %u oth %u", page, gProfTotal, gProfItcm, gProfOther);
    dsi_print(b);
    page = page + 1;
}
#endif
