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

/* the hottest buckets, three per line as "index samples" (RAM: index = (address - 0x02000000) >> 8; ITCM:
 * index = (address - 0x01ff8000) >> 6), 3 * lines per page. Pages, one per call: DSI_PROF_PAGES of RAM, two of
 * ITCM, one of ITCM callers (RAM buckets of the interrupted lr). */
static int prof_page(const unsigned short *cnt, unsigned n, unsigned char *done, int skip, int count, int w,
                     char *line) {
    int col = 0, shown = 0;
    line[0] = 0;
    for (int l = 0; l < skip + count; l++) {
        unsigned best = 0, bi = 0;
        for (unsigned i = 0; i < n; i++)
            if (cnt[i] > best && !(done[i >> 3] & (1u << (i & 7)))) best = cnt[i], bi = i;
        if (!best) break;
        done[bi >> 3] |= 1u << (bi & 7);
        if (l < skip) continue;
        char e[16];
        snprintf(e, sizeof e, "%0*x %4u ", w, bi, best);
        strcat(line, e);
        shown++;
        if (++col == 3) {
            extern void dsi_print(const char *s);
            dsi_print(line);
            line[0] = 0;
            col = 0;
        }
    }
    if (col) {
        extern void dsi_print(const char *s);
        dsi_print(line);
    }
    return shown;
}

void dsi_prof_report(int lines) {
    extern void dsi_print(const char *s);
    static unsigned char done[PROF_N / 8];
    static int page;
    char b[48];
    memset(done, 0, sizeof done);
    if (page < DSI_PROF_PAGES) {
        prof_page(gProfBucket, PROF_N, done, 3 * lines * page, 3 * lines, 4, b);
        snprintf(b, sizeof b, "p%d tot %u itcm %u oth %u", page, gProfTotal, gProfItcm, gProfOther);
    } else if (page < DSI_PROF_PAGES + 2) {
        prof_page(gProfItcmB, 512, done, 3 * lines * (page - DSI_PROF_PAGES), 3 * lines, 3, b);
        snprintf(b, sizeof b, "p%d itcm %u (64B buckets)", page, gProfItcm);
    } else {
        prof_page(gProfLr, PROF_N, done, 0, 3 * lines, 4, b);
        snprintf(b, sizeof b, "p%d lr callers of itcm", page);
    }
    dsi_print(b);
    page = page + 1 > DSI_PROF_PAGES + 2 ? 0 : page + 1;
}
#endif
