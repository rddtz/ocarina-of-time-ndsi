/* AUDIO_HW=1: the notes of the game's audio driver on the 16 sound channels of the DS, instead of the software
 * mixer (synthesis.c + audio_microcode.c). As the SM64 DSi port does it (Hydr8gon/sm64), adapted to OoT:
 * - samples were converted to the hardware's ADPCM at build time (tools/mksnd.py); they are read from the .nds on
 *   the first note that needs them and stay in a cache in RAM;
 * - one state per driver tick is queued for the ARM7 (dsi_audio_hw.h), which plays it at the right time;
 * - the driver may have more notes than channels: a new note takes the channel of the least important one.
 * Not reproduced: reverb, per-channel filters, comb filter, Haas delay and phase inversion (headset / surround). */
#ifdef AUDIO_HW
#include <string.h>
#include "ultra64.h"
#include "audio.h"
#include "../dsi_audio_hw.h"

extern void PortDbg(const char *s);
extern u32 (*rsp_prof_clock)(void); /* 33.5 MHz */
extern u32 gDsiAudioCycles;
extern void *fopen(), *memalign();
extern int fseek();
extern u32 fread();
extern void armDCacheFlush(const volatile void *p, u32 n);
extern void armDCacheInvalidate(const volatile void *p, u32 n);
extern void dsi_audio_hw_start(AhwShared *shared); /* dsi_audio.c */
extern void func_800DB2C0(s32 updateIndex, s32 noteIndex); /* synthesis.c: a note that ended: off for later ticks */

#ifndef AHW_CACHE
#define AHW_CACHE (1536 * 1024) /* RAM for samples */
#endif
#define MAX_NOTES 32
#define MAX_BLOCKS 192
#define SOUND_CLOCK 16756991.0f
#define TICK_SAMPLES (16000.0f / 59.8261f / 2) /* driver samples per tick (heap.c: 16 kHz, 2 ticks per retrace) */
#define HALF_RATE 36000.0f /* notes played faster than this use the half-rate copy: the DS mixes at 32.7 kHz */

typedef struct {
    u32 rom, end; /* the N64 sample: ROM address and length in samples */
    struct {
        u32 off, bytes, loop, ratio; /* loop: word of the loop point, 0 = one shot; ratio: rate factor, 16.16 */
    } copy[2]; /* full and half rate */
} SndEntry; /* tools/mksnd.py */

typedef struct {
    u32 off, size;   /* in sCache */
    u32 lastTick;    /* last queued tick that plays it */
    u16 entry, copy; /* sIndex[entry].copy[copy] */
} Block;

typedef struct {
    const void *key; /* what the channel plays: Sample* or wave table; NULL = no note */
    s8 ch;           /* channel, -1 = none */
    u8 flags;        /* AHW_*; AHW_START stays set until a tick with the note is queued */
    u16 pnt;
    u32 src, len;
    f32 ratio;       /* rate factor of the copy that plays */
    f32 freq;        /* the frequency timer and step were computed from */
    u32 timer, step; /* step: N64 samples per tick, 20.12 */
    u32 pos;         /* N64 samples played, 20.12 */
    s32 score;       /* importance, for stealing */
} HwNote;

static AhwShared *sShared;
static void *sFile;
static SndEntry *sIndex;
static u32 sCount;
static u8 *sCache;
static Block sBlocks[MAX_BLOCKS]; /* sorted by offset */
static s32 sNumBlocks;
static HwNote sNotes[MAX_NOTES];
static s8 sChNote[AHW_CHANNELS]; /* note of each channel, -1 = free */
static u32 sWr;
static s32 sFailed;

/* stats (dsi_gfx.c logs them) */
u32 gAhwLoads, gAhwLoadBytes, gAhwNoRoom, gAhwStolen, gAhwLost, gAhwMaxNotes, gAhwClipped, gAhwFull, gAhwCacheUsed, gAhwLoadCycles;

static s32 hw_init(void) {
    u32 head[2];
    s32 i;

    if (sShared != NULL) return 1;
    if (sFailed) return 0;
    sFailed = 1; /* until everything is there */
    sFile = fopen("nitro:/oot/oot_dsi.snd", "rb");
    if (sFile == NULL) sFile = fopen("sd:/oot/oot_dsi.snd", "rb");
    if (sFile == NULL || fread(head, 4, 2, sFile) != 2 || head[0] != 0x444E5344 /* DSND */) {
        PortDbg("audio: no oot_dsi.snd, no sound");
        return 0;
    }
    sCount = head[1];
    sIndex = memalign(32, sCount * sizeof(SndEntry));
    sCache = memalign(32, AHW_CACHE);
    if (sIndex == NULL || sCache == NULL || fread(sIndex, sizeof(SndEntry), sCount, sFile) != sCount) {
        PortDbg("audio: no memory for the samples, no sound");
        return 0;
    }
    for (i = 0; i < MAX_NOTES; i++) sNotes[i].ch = -1;
    for (i = 0; i < AHW_CHANNELS; i++) sChNote[i] = -1;
    sShared = memalign(32, sizeof(AhwShared));
    if (sShared == NULL) return 0;
    memset(sShared, 0, sizeof(AhwShared));
    armDCacheFlush(sShared, sizeof(AhwShared));
    dsi_audio_hw_start(sShared);
    sFailed = 0;
    return 1;
}

static u32 ticks_played(void) {
    armDCacheInvalidate(&sShared->rd, 32);
    return sShared->rd;
}

static s32 find_entry(u32 rom, u32 end) {
    s32 lo = 0, hi = (s32)sCount - 1;

    while (lo <= hi) {
        s32 mid = (lo + hi) >> 1;
        SndEntry *e = &sIndex[mid];
        if (e->rom == rom && e->end == end) return mid;
        if (e->rom < rom || (e->rom == rom && e->end < end)) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

static s32 block_in_use(Block *b, u32 played) {
    s32 i;

    if ((s32)(played - b->lastTick) <= 1) return 1; /* the ARM7 has not played the tick after its last one yet */
    for (i = 0; i < MAX_NOTES; i++) {
        if (sNotes[i].key != NULL && sNotes[i].ch >= 0 && sNotes[i].src == (u32)sCache + b->off) return 1;
    }
    return 0;
}

/* The sample copy in RAM, read from the file if it is not there. NULL = no room */
static Block *get_block(s32 entry, s32 copy) {
    u32 size = (sIndex[entry].copy[copy].bytes + 31) & ~31;
    u32 played;
    s32 i, j;

    for (i = 0; i < sNumBlocks; i++) {
        if (sBlocks[i].entry == entry && sBlocks[i].copy == copy) return &sBlocks[i];
    }
    played = ticks_played();
    for (;;) {
        u32 at = 0;
        s32 oldest = -1;

        for (i = 0; i <= sNumBlocks; i++) { /* first gap that fits */
            u32 end = i < sNumBlocks ? sBlocks[i].off : AHW_CACHE;
            if (end - at >= size && sNumBlocks < MAX_BLOCKS) {
                Block *b = &sBlocks[i];
                for (j = sNumBlocks; j > i; j--) sBlocks[j] = sBlocks[j - 1];
                sNumBlocks++;
                b->off = at, b->size = size, b->entry = entry, b->copy = copy, b->lastTick = sWr;
                {
                    u32 t0 = rsp_prof_clock ? rsp_prof_clock() : 0;
                    fseek(sFile, sIndex[entry].copy[copy].off, 0);
                    fread(sCache + at, 1, sIndex[entry].copy[copy].bytes, sFile);
                    armDCacheFlush(sCache + at, size);
                    if (rsp_prof_clock) gAhwLoadCycles += rsp_prof_clock() - t0;
#ifdef DSI_SLOW
                    { extern u32 gDsiSlow[8]; gDsiSlow[7] += rsp_prof_clock() - t0; }
#endif
                }
                gAhwLoads++, gAhwLoadBytes += size, gAhwCacheUsed += size;
                return b;
            }
            if (i < sNumBlocks) at = sBlocks[i].off + sBlocks[i].size;
        }
        for (i = 0; i < sNumBlocks; i++) { /* make room: the least recently played goes */
            if ((oldest < 0 || (s32)(sBlocks[i].lastTick - sBlocks[oldest].lastTick) < 0) &&
                !block_in_use(&sBlocks[i], played)) {
                oldest = i;
            }
        }
        if (oldest < 0) {
            gAhwNoRoom++;
            return NULL;
        }
        gAhwCacheUsed -= sBlocks[oldest].size;
        sNumBlocks--;
        for (i = oldest; i < sNumBlocks; i++) sBlocks[i] = sBlocks[i + 1];
    }
}

static void release_channel(HwNote *n) {
    if (n->ch >= 0) sChNote[n->ch] = -1;
    n->ch = -1;
}

static void end_note(HwNote *n) {
    release_channel(n);
    n->key = NULL;
}

/* A channel for note idx: a free one, or the one of the least important note if that is not above idx's */
static void take_channel(s32 idx) {
    HwNote *n = &sNotes[idx], *low = NULL;
    s32 i;

    for (i = 0; i < AHW_CHANNELS; i++) {
        if (sChNote[i] < 0) {
            sChNote[i] = idx, n->ch = i;
            return;
        }
        if (low == NULL || sNotes[sChNote[i]].score < low->score) low = &sNotes[sChNote[i]];
    }
    if (low->score > n->score) {
        gAhwLost++;
        return;
    }
    gAhwStolen++;
    i = low->ch;
    release_channel(low);
    sChNote[i] = idx, n->ch = i;
}

/* Sets up what the channel plays for a note that starts (or changes its sample or wave). 0 = nothing to play */
static s32 load_source(HwNote *n, NoteSampleState *st, f32 freq) {
    if (st->bitField1.isSyntheticWave) {
        if (st->bitField1.bookOffset != 0) { /* noise: the N64 plays the driver's code as samples */
            n->src = (u32)gWaveSamples[8] & ~3;
            n->len = 0x4000;
        } else {
            n->src = (u32)st->waveSampleAddr;
            n->len = WAVE_SAMPLE_COUNT * SAMPLE_SIZE / 4;
            armDCacheFlush((void *)n->src, WAVE_SAMPLE_COUNT * SAMPLE_SIZE);
        }
        n->pnt = 0;
        n->flags = AHW_LOOP;
        n->ratio = 1.0f;
    } else {
        Sample *s = st->tunedSample->sample;
        s32 e = s->medium == MEDIUM_RAM ? -1 : find_entry((u32)s->sampleAddr, s->loop->header.end);
        s32 copy = freq > HALF_RATE;
        Block *b;

        if (e < 0 || (b = get_block(e, copy)) == NULL) return 0;
        n->src = (u32)sCache + b->off;
        n->pnt = sIndex[e].copy[copy].loop;
        n->len = sIndex[e].copy[copy].bytes / 4 - n->pnt;
        n->flags = AHW_ADPCM | (n->pnt ? AHW_LOOP : 0);
        n->ratio = sIndex[e].copy[copy].ratio * (1.0f / 65536.0f);
    }
    n->freq = -1.0f; /* recompute the timer */
    return 1;
}

static void note_tick(s32 idx, NoteSampleState *st, s32 updateIndex) {
    Note *note = &gAudioCtx.notes[idx];
    HwNote *n = &sNotes[idx];
    const void *key;
    u32 vol;
    f32 freq;

    if (!st->bitField0.enabled) {
        if (n->key != NULL) end_note(n);
        return;
    }
    key = st->bitField1.isSyntheticWave ? (void *)st->waveSampleAddr : (void *)st->tunedSample->sample;
    if (key == NULL) {
        end_note(n);
        return;
    }
    freq = NOTE_HW_FREQ(st) * (s32)gAudioCtx.audioBufferParameters.samplingFrequency; /* Hz, of the N64 sample */
    vol = st->targetVolLeft + st->targetVolRight;
    if (st->gain > 0x10) vol = vol * st->gain >> 4;
    n->score = ((s32)note->playbackState.priority << 16) + (vol > 0xFFFF ? 0xFFFF : vol);
    if (st->bitField0.needsInit) {
        st->bitField0.needsInit = false;
        note->sampleState.bitField0.finished = false;
        n->pos = 0;
        n->flags = 0;
        n->key = NULL;
    } else if (n->key == NULL) {
        return; /* nothing to play since its start */
    }
    if (n->key != key) {
        u32 fresh = n->key == NULL ? AHW_RAMP0 : 0;
        n->key = key;
        if (!load_source(n, st, freq)) {
            end_note(n);
            return;
        }
        n->flags |= AHW_START | fresh;
        if (n->ch < 0) take_channel(idx);
    } else if (n->ch < 0 && (n->flags & AHW_LOOP)) { /* a looping note without a channel: when one is free */
        s32 i;
        for (i = 0; i < AHW_CHANNELS && n->ch < 0; i++) {
            if (sChNote[i] < 0 && load_source(n, st, freq)) {
                n->flags |= AHW_START | AHW_RAMP0;
                sChNote[i] = idx, n->ch = i;
            }
        }
    }
    if (freq != n->freq) {
        f32 t = SOUND_CLOCK / (freq * n->ratio);
        n->freq = freq;
        n->timer = !(freq > 0.0f) || t > 65535.0f ? 65535 : t < 64.0f ? 64 : (u32)(t + 0.5f);
        n->step = (u32)(freq * (TICK_SAMPLES * 4096.0f / 16000.0f));
    }
    if (!(n->flags & AHW_LOOP)) { /* the driver frees the note when its sample ends */
        n->pos += n->step;
        if ((n->pos >> 12) >= st->tunedSample->sample->loop->header.end) {
            note->sampleState.bitField0.finished = true;
            func_800DB2C0(updateIndex, idx);
        }
    }
}

/* gAudioCtx.sampleStates of one driver tick -> a queued AhwTick */
static void queue_tick(s32 updateIndex) {
    NoteSampleState *states = &gAudioCtx.sampleStates[gAudioCtx.numNotes * updateIndex];
    AhwTick *t;
    s32 i, j;
    u32 active = 0;

    if (!hw_init()) return;
    /* ended notes first: their channels are free for the ones that start on this tick */
    for (i = 0; i < MAX_NOTES; i++) {
        if (sNotes[i].key != NULL && (i >= gAudioCtx.numNotes || !states[i].bitField0.enabled)) end_note(&sNotes[i]);
    }
    for (i = 0; i < gAudioCtx.numNotes && i < MAX_NOTES; i++) {
        note_tick(i, &states[i], updateIndex);
        active += sNotes[i].key != NULL;
    }
    if (active > gAhwMaxNotes) gAhwMaxNotes = active;
    if (sWr - ticks_played() >= AHW_TICKS) { /* the ARM7 is not playing: starts in this tick are lost */
        gAhwFull++;
        return;
    }
    t = &sShared->tick[sWr % AHW_TICKS];
    for (i = 0; i < AHW_CHANNELS; i++) {
        AhwVoice *v = &t->v[i];
        HwNote *n;
        NoteSampleState *st;
        u32 l, r, vol;

        if (sChNote[i] < 0) {
            v->src = 0;
            continue;
        }
        n = &sNotes[(s32)sChNote[i]];
        st = &states[(s32)sChNote[i]];
        l = st->targetVolLeft, r = st->targetVolRight;
        if (st->gain > 0x10) l = l * st->gain >> 4, r = r * st->gain >> 4;
        vol = l + r;
        if (n->freq == 0.0f) vol = 0; /* muted (playback.c): the N64 mixes silence */
        v->pan = vol == 0 ? 64 : l == 0 ? 127 : r * 128 / (l + r) > 127 ? 127 : r * 128 / (l + r);
        if (vol >= AHW_VOL_ONE) gAhwClipped++, vol = AHW_VOL_ONE;
        v->vol = vol;
        v->src = n->src;
        v->len = n->len;
        v->pnt = n->pnt;
        v->timer = n->timer;
        v->flags = n->flags;
        n->flags &= ~(AHW_START | AHW_RAMP0);
        for (j = 0; j < sNumBlocks; j++) {
            if ((u32)sCache + sBlocks[j].off == n->src) sBlocks[j].lastTick = sWr;
        }
    }
    armDCacheFlush(t, sizeof(AhwTick));
    sShared->wr = ++sWr;
    armDCacheFlush((void *)&sShared->wr, 4);
}

/* One driver tick (synthesis.c, AudioSynth_Update) */
void DsiAudioHw_Tick(s32 updateIndex) {
    u32 t0 = rsp_prof_clock ? rsp_prof_clock() : 0;

    queue_tick(updateIndex);
    if (rsp_prof_clock) gDsiAudioCycles += rsp_prof_clock() - t0;
}

void dsi_audio_hw_stats(u32 out[4]) { /* times the queue ran dry, ticks skipped, ticks queued, channels playing */
    if (sShared == NULL) {
        out[0] = out[1] = out[2] = out[3] = 0;
        return;
    }
    ticks_played();
    out[0] = sShared->dry, out[1] = sShared->skips, out[2] = sWr - sShared->rd, out[3] = sShared->busy;
}
#endif /* AUDIO_HW */
