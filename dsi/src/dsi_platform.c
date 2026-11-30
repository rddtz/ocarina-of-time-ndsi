/* What game/port/src/3ds_main.c and the 3DS backends provided, for the DSi.
 * Audio is muted for now: the audio hooks do nothing. */
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- logging: bottom screen + a RAM ring read over GDB (g_dsi_log) ---- */
char g_dsi_log[16384];
unsigned g_dsi_log_len;

void dsi_log(const char *s) {
    while (*s) {
        g_dsi_log[g_dsi_log_len++ % sizeof(g_dsi_log)] = *s++;
    }
    g_dsi_log[g_dsi_log_len++ % sizeof(g_dsi_log)] = '\n';
    g_dsi_log[g_dsi_log_len % sizeof(g_dsi_log)] = 0;
}

int dsi_quiet; /* > 0: PortDbg only goes to the RAM log (a dump owns the screen) */

void PortDbg(const char *s) {
    dsi_log(s);
    if (!dsi_quiet) fprintf(stderr, "%s\n", s);
}

/* screen + RAM log, even when quiet */
void dsi_print(const char *s) {
    dsi_log(s);
    fprintf(stderr, "%s\n", s);
}

void dsi_screen_clear(void) {
    consoleClear();
}
void PortDbgX(const char *label, unsigned val) {
    char b[96];
    snprintf(b, sizeof(b), "%s %08x", label, val);
    PortDbg(b);
}
void PortLogFast(const char *s) {
    PortDbg(s);
}
void PortLogFastX(const char *label, unsigned val) {
    PortDbgX(label, val);
}

/* ---- time: N64 OSTime counts at 46.875 MHz (CPU clock / 2 on N64 is 62.5 MHz; libultra OS_CLOCK_RATE) ---- */
static u64 sTicks; /* 33.513982 MHz / 1024 timer ticks accumulated */
static u16 sLast;
static int sTimerOn;
static void timer_poll(void) {
    if (!sTimerOn) {
        TIMER_CR(0) = 0;
        TIMER_DATA(0) = 0;
        TIMER_CR(0) = TIMER_ENABLE | TIMER_DIV_1024;
        sTimerOn = 1;
        sLast = 0;
    }
    u16 now = TIMER_DATA(0);
    sTicks += (u16)(now - sLast);
    sLast = now;
}
u64 osGetTime(void) {
    timer_poll();
    /* 32728.5 Hz -> 46875000 Hz (OS_CLOCK_RATE 62500000 * 3 / 4) */
    return sTicks * 46875000ull / 32728ull;
}
u64 svcGetSystemTick(void) { /* 3DS tick: 268111856 Hz */
    timer_poll();
    return sTicks * 268111856ull / 32728ull;
}

/* ---- 3DS linear memory -> plain heap ---- */
void *linearAlloc(size_t size) {
    return malloc(size);
}
void linearFree(void *p) {
    free(p);
}
u32 linearSpaceFree(void) {
    return 0;
}

/* ---- audio (muted) ---- */
void Port3ds_PumpAudioInLoad(void) {}
void Port3ds_AudioTaskRun(void *task) { (void)task; }
void Port3ds_AudioSubmitAi(const s16 *stereo, int nframes) { (void)stereo; (void)nframes; }
int Port3ds_AudioQueuedFrames(void) { return 0; }

/* ---- input: N64 pad bits (CONT_*), D-pad as the analog stick for now ---- */
unsigned short PortInput_GetPad(signed char *outX, signed char *outY) {
    scanKeys();
    u32 k = keysHeld();
    signed char x = 0, y = 0;
    if (k & KEY_LEFT) x = -80;
    if (k & KEY_RIGHT) x = 80;
    if (k & KEY_UP) y = 80;
    if (k & KEY_DOWN) y = -80;
    if (outX) *outX = x;
    if (outY) *outY = y;
    unsigned short b = 0;
    if (k & KEY_A) b |= 0x8000;      /* A */
    if (k & KEY_B) b |= 0x4000;      /* B */
    if (k & KEY_L) b |= 0x2000;      /* Z */
    if (k & KEY_START) b |= 0x1000;  /* START */
    if (k & KEY_R) b |= 0x0010;      /* R */
    if (k & KEY_X) b |= 0x0001;      /* C-right */
    if (k & KEY_Y) b |= 0x0002;      /* C-left */
    if (k & KEY_SELECT) b |= 0x0004; /* C-down */
    return b;
}

/* ---- 3DS presentation settings: N64 defaults ---- */
int gPortWidescreen = 0;
int gPortStereoFlatScene = 0;
float gPortStereoSep = 0.0f, gPortStereoConv = 0.0f, gPortStereoFocusW = 0.0f;
int gPortMenuInput = 0;
unsigned gPortPlaySerial = 0;
int gPortInterpOn = 0;
int gPortInCutscene = 0;
s8 gPortCamX = 0, gPortCamY = 0;

/* ---- features not ported yet ---- */
u16 PortZBuf_Read(s32 x, s32 y) { (void)x; (void)y; return 0xFFFC; } /* far plane */
void Port3ds_CaptureFrame5551(void *dst) { (void)dst; }
int PortJpeg_DecodeRoomImageInPlace(void *data) { (void)data; return 0; } /* prerendered backgrounds: later */
void PortOverlayStatics_Reset(uintptr_t vromStart) { (void)vromStart; } /* overlay .data reset: later */
void gfx_texture_cache_invalidate_range(const void *start, u32 size) { (void)start; (void)size; }

/* ---- assets come from the VROM image only: no natively linked asset map ---- */
typedef struct { void *romStart, *romEnd, *native; } VromMapEntry;
VromMapEntry gVromMap[1];
u32 gVromMapCount = 0;

/* ---- frame pacing: one game update lasts at least R_UPDATE_RATE retraces, as on N64 ---- */
static volatile u32 sVBlanks;
static void on_vblank(void) {
    sVBlanks++;
}
/* 32-bit cycle counter: timer 2 at the bus clock (33.5 MHz) cascading into timer 3 */
static uint32_t prof_clock(void) {
    u16 hi, lo;
    do {
        hi = TIMER_DATA(3);
        lo = TIMER_DATA(2);
    } while (hi != TIMER_DATA(3));
    return ((uint32_t)hi << 16) | lo;
}

void dsi_pace_init(void) {
    extern uint32_t (*rsp_prof_clock)(void);
    irqSet(IRQ_VBLANK, on_vblank);
    irqEnable(IRQ_VBLANK);
    TIMER_CR(2) = 0;
    TIMER_CR(3) = 0;
    TIMER_DATA(2) = 0;
    TIMER_DATA(3) = 0;
    TIMER_CR(3) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(2) = TIMER_ENABLE | TIMER_DIV_1;
    rsp_prof_clock = prof_clock;
}
void dsi_pace(int rate) {
    static u32 last;
    if (rate < 1) rate = 1;
    if (rate > 6) rate = 6;
    while ((u32)(sVBlanks - last) < (u32)rate) swiWaitForVBlank();
    last = sVBlanks;
}
unsigned dsi_vblank_count(void) {
    return sVBlanks;
}
