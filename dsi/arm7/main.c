/* ARM7 program: calico's default (ds7_maine) without maxmod, plus the DSi sound output setup.
 * In DSi mode the NITRO sound channels reach the speakers only if SNDEXCNT is enabled, unmuted and mixes
 * the NITRO side in; a launcher may leave it DSP-only or muted (silent on hardware, fine in melonDS). */
#include <calico.h>

static void sndex_setup(void) {
    if (!systemIsTwlMode()) return;
    u16 v = REG_SNDEXCNT;
    v &= (u16) ~(SNDEXCNT_MUTE | SNDEXCNT_MIX_RATIO(0xf));
    v |= SNDEXCNT_MIX_RATIO(8) | SNDEXCNT_ENABLE; /* NITRO 8/8, DSP 0/8 */
    REG_SNDEXCNT = v;
}

int main(void) {
    envReadNvramSettings();
    keypadStartExtServer();
    REG_DISPSTAT = (REG_DISPSTAT & ~0x38) | 0x08; /* VBlank IRQ only */
    {
        u32 ime = REG_IME;
        REG_IME = 0;
        REG_IE |= IRQ_VBLANK;
        REG_IME = ime;
    }
    rtcInit();
    rtcSyncTime();
    pmInit();
    blkInit();
    touchInit();
    touchStartServer(80, 28);
    soundStartServer(12);
    sndex_setup();
    micStartServer(4);
    wlmgrStartServer(20);
    while (pmMainLoop()) threadIrqWait(true, IRQ_VBLANK);
    return 0;
}
