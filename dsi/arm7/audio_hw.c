/* AUDIO_HW=1, ARM7 side: plays the queued driver ticks (dsi/src/dsi_audio_hw.h) on the 16 sound channels.
 * The register writes follow play_notes of the SM64 DSi port (Hydr8gon/sm64, src/nds/arm7/nds_audio.c, CC0);
 * volumes are ramped over each tick in STEPS steps, as the N64 envelope mixer ramps them. */
#include <calico.h>
#include "../src/dsi_audio_hw.h"

#define STEPS 4
/* 2 ticks per VBlank period (263 lines * 355 dots * 6 clocks), in system ticks of 64 clocks */
#define STEP_PERIOD (263 * 355 * 6 / 64 / 2 / STEPS)
#define FADE_AFTER (16 * STEPS) /* steps without a tick (a long load) before the sound fades out */
#define TRIM_WINDOW 32          /* ticks: a queue never shorter than TRIM_KEEP over this many is shortened by one */
#define TRIM_KEEP 12
#define FILL_MAX 44

static AhwShared *sShared;
static TickTask sTask;
static struct {
    s32 vol, target; /* 16.8 */
    u8 pan;
} sCh[AHW_CHANNELS];
static u32 sStep, sDrySteps, sMinFill = ~0u, sWindow, sMaster = 127;

static u32 vol_bits(u32 v) { /* AHW_VOL_ONE = 128/128; the divider keeps 7 bits of precision for quiet notes */
    if (v < 254) return SOUNDxCNT_VOL(v >> 1) | SOUNDxCNT_VOL_DIV(SoundVolDiv_16);
    if (v < 1016) return SOUNDxCNT_VOL(v >> 3) | SOUNDxCNT_VOL_DIV(SoundVolDiv_4);
    if (v < 2032) return SOUNDxCNT_VOL(v >> 4) | SOUNDxCNT_VOL_DIV(SoundVolDiv_2);
    v >>= 5;
    return SOUNDxCNT_VOL(v > 127 ? 127 : v);
}

static void start_channel(unsigned i, const AhwVoice *v) {
    REG_SOUNDxCNT(i) = 0;
    REG_SOUNDxSAD(i) = v->src;
    REG_SOUNDxTMR(i) = -v->timer;
    REG_SOUNDxPNT(i) = v->pnt;
    REG_SOUNDxLEN(i) = v->len;
    REG_SOUNDxCNT(i) = SOUNDxCNT_ENABLE | vol_bits(sCh[i].vol >> 8) | SOUNDxCNT_PAN(v->pan) |
                       SOUNDxCNT_FMT(v->flags & AHW_ADPCM ? SoundFmt_ImaAdpcm : SoundFmt_Pcm16) |
                       SOUNDxCNT_MODE(v->flags & AHW_LOOP ? SoundMode_Repeat : SoundMode_OneShot);
}

static void play_tick(const AhwTick *t) {
    for (unsigned i = 0; i < AHW_CHANNELS; i++) {
        const AhwVoice *v = &t->v[i];
        if (!v->src) {
            REG_SOUNDxCNT(i) = 0;
            sCh[i].vol = sCh[i].target = 0;
            continue;
        }
        sCh[i].target = v->vol << 8;
        sCh[i].pan = v->pan;
        if (v->flags & AHW_START) {
            if (v->flags & AHW_RAMP0) sCh[i].vol = 0;
            start_channel(i, v);
        } else {
            REG_SOUNDxTMR(i) = -v->timer;
        }
    }
}

static void step(TickTask *task) { /* IRQ mode */
    AhwShared *s = sShared;
    if (sStep == 0) {
        u32 fill = s->wr - s->rd;
        if (fill == 0) { /* hold the notes; after a while fade out, a chord would hang through a scene load */
            if (sDrySteps++ == 0 && s->rd) s->dry++;
            if (sDrySteps > FADE_AFTER && sMaster) soundSetMixerVolume(--sMaster);
            return;
        }
        sDrySteps = 0;
        if (sMaster != 127) soundSetMixerVolume(sMaster = 127);
        if (fill < sMinFill) sMinFill = fill;
        if (fill > FILL_MAX || (++sWindow >= TRIM_WINDOW && sMinFill > TRIM_KEEP)) {
            play_tick(&s->tick[s->rd++ % AHW_TICKS]);
            s->skips++;
            sWindow = TRIM_WINDOW;
        }
        if (sWindow >= TRIM_WINDOW) sWindow = 0, sMinFill = ~0u;
        play_tick(&s->tick[s->rd % AHW_TICKS]);
        s->rd++;
    }
    u32 busy = 0, left = STEPS - sStep;
    for (unsigned i = 0; i < AHW_CHANNELS; i++) {
        if (!(REG_SOUNDxCNT(i) & SOUNDxCNT_ENABLE)) continue;
        busy |= 1u << i;
        s32 d = sCh[i].target - sCh[i].vol;
        sCh[i].vol += left == 1 ? d : left == 2 ? d / 2 : left == 4 ? d / 4 : d / 3;
        REG_SOUNDxVOL(i) = vol_bits(sCh[i].vol >> 8);
        REG_SOUNDxPAN(i) = sCh[i].pan;
    }
    s->busy = busy;
    sStep = (sStep + 1) % STEPS;
}

static void on_start(void *user, u32 imm) { /* imm: the queue's address / 32 (calico took it out of the packet) */
    if (sShared) return;
    sShared = (AhwShared *)(imm << 5);
    tickTaskStart(&sTask, step, STEP_PERIOD, STEP_PERIOD);
}

/* The lid's sleep cuts the mixer's power: the ticks stop with it, and after it the looping notes of the last tick
 * start again, faded in (a one-shot sample that was playing is lost). */
static void on_power(void *user, PmEvent event) {
    if (!sShared) return;
    if (event != PmEvent_OnWakeup) tickTaskStop(&sTask);
    if (event == PmEvent_OnReset) { /* the program ends: nothing may play on in the loader */
        for (unsigned i = 0; i < AHW_CHANNELS; i++) REG_SOUNDxCNT(i) = 0;
    }
    if (event != PmEvent_OnWakeup) return;
    for (unsigned i = 0; i < AHW_CHANNELS; i++) {
        const AhwVoice *v = &sShared->tick[(sShared->rd - 1) % AHW_TICKS].v[i];
        sCh[i].vol = 0;
        if (sShared->rd && v->src && (v->flags & AHW_LOOP)) start_channel(i, v);
        else REG_SOUNDxCNT(i) = 0;
    }
    tickTaskStart(&sTask, step, STEP_PERIOD, STEP_PERIOD);
}

void audio_hw_init(void) {
    static PmEventCookie cookie;
    pmAddEventHandler(&cookie, on_power, NULL);
    pxiSetHandler(PxiChannel_User0, on_start, NULL);
}
