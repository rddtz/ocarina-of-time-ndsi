/* ARM7 program: calico's default (ds7_maine) without maxmod, plus the DSi sound output setup.
 * In DSi mode the NITRO sound channels reach the speakers only if SNDEXCNT is enabled, unmuted and mixes
 * the NITRO side in; a launcher may leave it DSP-only or muted (silent on hardware, fine in melonDS). */
#include <calico.h>
#ifdef AUDIO_HW
extern void audio_hw_init(void); /* audio_hw.c */
#endif

/* Wanted SNDEXCNT: enabled, unmuted, NITRO 8/8 and DSP 0/8, other bits (I2S frequency) as found. GBATEK: the
 * frequency bit changes only while bit 15 is clear, so a change goes through a disabled write first. Kept
 * applied every VBlank: the ARM9's sound power-on (soundPowerOn) comes later and may reset the I2S path,
 * which left the speakers silent on hardware while melonDS played. */
static void sndex_setup(void) {
    if (!systemIsTwlMode()) return;
    u16 cur = REG_SNDEXCNT;
    u16 v = (u16)((cur & ~(SNDEXCNT_MUTE | SNDEXCNT_MIX_RATIO(0xf))) | SNDEXCNT_MIX_RATIO(8) | SNDEXCNT_ENABLE);
    if (cur == v) return;
    REG_SNDEXCNT = (u16)(v & ~SNDEXCNT_ENABLE);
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
#ifdef AUDIO_HW
    audio_hw_init();
#endif
    pmSoundSetAmpPower(true); /* speaker amplifier (the sound server switches it with soundPowerOn too) */
    sndex_setup();
    micStartServer(4);
    wlmgrStartServer(20);
    while (pmMainLoop()) {
        threadIrqWait(true, IRQ_VBLANK);
        sndex_setup();
    }
    return 0;
}
