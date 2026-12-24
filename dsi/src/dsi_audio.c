/* Audio output: the game's audio driver and its microcode (game/port/src/audio_microcode.c) run on the ARM9
 * once per retrace, like the N64 audio thread; each finished AI buffer (s16 stereo, 32 kHz) is split into two
 * looping PCM16 sound channels (0 = left, 1 = right) used as a ring. The play position is derived from timer 0:
 * one sample every 2 * soundTimerFromHz(RATE) bus cycles, one timer tick every 1024. */
#include <nds.h>
#include <calico/nds/arm9/sound.h>
#include <string.h>
#include <stdlib.h>

#ifdef AUDIO_HW /* the notes play on the sound channels (dsi_audio_hw.h): nothing below is mixed or streamed */
#include <calico/nds/pxi.h>
#include "dsi_audio_hw.h"
void dsi_audio_hw_start(AhwShared *shared) {
    soundInit();
    soundPowerOn();
    soundSetMixerVolume(127);
    pxiWaitRemote(PxiChannel_User0);
    pxiSend(PxiChannel_User0, (u32)shared >> 5);
}
#endif

#define RATE 16000 /* game/src/audio/internal/heap.c halves the N64 rate on DSi */
#define RING 4096 /* samples per channel, 256 ms */
#define LEAD 128  /* samples kept between the play position and fresh writes after an underrun */

extern u64 dsi_ticks(void);
extern void PortAudio_RunTask(void *task);

static s16 *sRing[2];
static u64 sStartTick;
static u32 sWritten; /* samples written since start (absolute) */
static int sStarted;
u32 gDsiAudioUnderruns, gDsiAudioDrops, gDsiAudioCycles;
u32 gDsiAudioPeak; /* debug: largest |sample| submitted since the last stats line */
u32 gPortAudioSpMin; /* DSI_AUDIO_PROF: lowest stack pointer at an audio task (audio_microcode.c) */
u32 gDsiAudioSamples; /* debug: samples submitted since the last stats line */

/* 3DS pump bookkeeping that Port3ds_PumpAudio (ultra_shims.c) reads and writes */
volatile unsigned char gPortProf;
volatile int gPortInAudioPump;
u32 gPortPerfPumpGapMaxUs, gPortPerfPumpGapsLong, gPortPerfPumpLongestUs;
u64 gPortPerfAudioMain;
int gPortPerfStagesOn;
u64 gPortPerfAudOpTicks[32];
int svcQueryMemory(void *info, unsigned *flags, unsigned addr) { (void)info; (void)flags; (void)addr; return -1; }
void Port3ds_ScanBetweenUpdates(void) {}

static u32 played(void) {
    if (!sStarted) return 0;
    return (u32)((dsi_ticks() - sStartTick) * 1024u / (2u * soundTimerFromHz(RATE)));
}

static void start(void) {
    unsigned timer = soundTimerFromHz(RATE);
    soundPreparePcm(0, 2047, 0, timer, SoundMode_Repeat, SoundFmt_Pcm16, sRing[0], 0, RING * 2 / 4);
    soundPreparePcm(1, 2047, 127, timer, SoundMode_Repeat, SoundFmt_Pcm16, sRing[1], 0, RING * 2 / 4);
    soundStart(3);
    sStartTick = dsi_ticks();
    sStarted = 1;
}

/* before the lid's sleep: the stream ends, and starts again as at boot with the next frames */
void dsi_audio_sleep(void) {
    if (!sStarted) return;
    soundStop(3);
    sStarted = 0;
    sWritten = 0;
}

void Port3ds_AudioTaskRun(void *task) {
    extern uint32_t (*rsp_prof_clock)(void);
    uint32_t t0 = rsp_prof_clock ? rsp_prof_clock() : 0;
#ifdef DSI_DIAG
    extern volatile unsigned char gDsiStage;
    gDsiStage = 61;
    PortAudio_RunTask(task);
    gDsiStage = 62;
#else
    PortAudio_RunTask(task);
#endif
    if (rsp_prof_clock) gDsiAudioCycles += rsp_prof_clock() - t0;
}

void Port3ds_AudioSubmitAi(const s16 *stereo, int nframes) {
#ifdef AUDIO_HW
    return; /* silence: only the driver's buffer rotation is left */
#endif
    if (!stereo || nframes <= 0) return;
    gDsiAudioSamples += (u32)nframes;
    if (!sRing[0]) {
        soundInit();
        soundPowerOn();
        soundSetMixerVolume(127);
        sRing[0] = memalign(32, RING * 2);
        sRing[1] = memalign(32, RING * 2);
        if (!sRing[0] || !sRing[1]) return;
        memset(sRing[0], 0, RING * 2);
        memset(sRing[1], 0, RING * 2);
        DC_FlushRange(sRing[0], RING * 2);
        DC_FlushRange(sRing[1], RING * 2);
    }
    u32 pos = played();
    if (sStarted && (s32)(sWritten - pos) < 0) { /* ran dry: resume a little ahead of the play position */
        gDsiAudioUnderruns++;
        sWritten = pos + LEAD;
    }
    if (sStarted && sWritten - pos + (u32)nframes > RING - 64) { /* too far ahead: drop this frame */
        gDsiAudioDrops++;
        return;
    }
    for (int i = 0; i < nframes; i++) {
        u32 w = (sWritten + (u32)i) & (RING - 1);
        u32 m = (u32)abs(stereo[2 * i]);
        if (m > gDsiAudioPeak) gDsiAudioPeak = m;
        sRing[0][w] = stereo[2 * i];
        sRing[1][w] = stereo[2 * i + 1];
    }
    {
        u32 a = sWritten & (RING - 1), n = (u32)nframes;
        u32 first = a + n > RING ? RING - a : n;
        DC_FlushRange(sRing[0] + a, first * 2);
        DC_FlushRange(sRing[1] + a, first * 2);
        if (first < n) {
            DC_FlushRange(sRing[0], (n - first) * 2);
            DC_FlushRange(sRing[1], (n - first) * 2);
        }
    }
    sWritten += (u32)nframes;
    if (!sStarted && sWritten >= 512) start(); /* begin once a few frames are queued */
}

/* Samples queued and not yet played (osAiGetLength / 4), minus a margin: the engine keeps about one frame
 * queued, enough on the N64 where audio runs every retrace; here pumps come in bursts after each game
 * update (3-6 retraces apart), so it is told less is queued and keeps MARGIN more. */
#define MARGIN 1600 /* 100 ms */
int Port3ds_AudioQueuedFrames(void) {
    s32 q = sStarted ? (s32)(sWritten - played()) : (s32)sWritten;
    q -= MARGIN;
    return q > 0 ? q : 0;
}
