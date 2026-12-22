/* AUDIO_HW=1: the game's notes on the 16 sound channels. The ARM9 (dsi/src/game/dsi_audio_hw.c) runs the audio
 * driver in bursts, once per game update, and queues one AhwTick per driver tick (2 per retrace); the ARM7
 * (dsi/arm7/audio_hw.c) plays them at the real rate. */
#ifndef DSI_AUDIO_HW_H
#define DSI_AUDIO_HW_H
/* plain types: read by the game's freestanding world, libnds and calico */
#define AHW_CHANNELS 16
#define AHW_TICKS 64      /* queue length, a power of 2 (0.53 s) */
#define AHW_VOL_ONE 0x1000 /* vol of a channel playing its samples as they are */

enum { AHW_START = 1, AHW_RAMP0 = 2, AHW_LOOP = 4, AHW_ADPCM = 8 }; /* RAMP0: a new note, its volume starts at 0 */

typedef struct {
    unsigned int src;   /* 0 = channel off */
    unsigned int len;   /* words, after the loop point */
    unsigned short pnt;   /* loop point, words */
    unsigned short timer; /* sound clocks per sample */
    unsigned short vol;   /* left + right at the end of the tick, AHW_VOL_ONE = 1 */
    unsigned char pan;    /* 0..127 */
    unsigned char flags;
} AhwVoice;

typedef struct {
    AhwVoice v[AHW_CHANNELS];
} AhwTick;

typedef struct {
    /* written by the ARM9 */
    volatile unsigned int wr; /* ticks queued since boot */
    unsigned int pad0[7];
    /* written by the ARM7, on its own ARM9 cache line */
    volatile unsigned int rd;    /* ticks played */
    volatile unsigned int dry;   /* times the queue ran dry (the channels hold their last state) */
    volatile unsigned int skips; /* ticks played at once to shorten a long queue */
    volatile unsigned int busy;  /* debug: channels the hardware is playing, one bit each */
    unsigned int pad1[4];
    AhwTick tick[AHW_TICKS];
} AhwShared;

#endif
