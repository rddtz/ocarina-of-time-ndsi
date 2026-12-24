/* What game/port/src/3ds_main.c and the 3DS backends provided, for the DSi.
 * Audio is muted for now: the audio hooks do nothing. */
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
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
#ifdef DSI_SLOW
static uint32_t prof_clock(void);
#endif
extern int dsi_panel_on; /* the bottom screen is the touch panel (dsi_panel.c): logs go to the RAM log only */

void PortDbg(const char *s) {
    dsi_log(s);
    if (!dsi_quiet && !dsi_panel_on) fprintf(stderr, "%s\n", s);
}

/* screen + RAM log, even when quiet */
void dsi_print(const char *s) {
    dsi_log(s);
    if (!dsi_panel_on) fprintf(stderr, "%s\n", s);
}

void dsi_screen_clear(void) {
    if (!dsi_panel_on) consoleClear();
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
/* ticks * mul / 32728 without a 64-bit division (a library call of a few hundred cycles, and the game reads the
 * clock often): exact while the tick count fits 32 bits (36 hours); mul = a * 32728 + b */
static u64 ticks_scale(u64 ticks, u32 mul, u32 a, u32 b) {
    if (ticks >> 32) return ticks * mul / 32728ull;
    u32 t = (u32)ticks, q = t / 32728u, r = t % 32728u;
    return (u64)q * mul + r * a + r * b / 32728u;
}
u64 osGetTime(void) {
    timer_poll();
    /* 32728.5 Hz -> 46875000 Hz (OS_CLOCK_RATE 62500000 * 3 / 4) */
    return ticks_scale(sTicks, 46875000u, 1432u, 8504u);
}
u64 dsi_ticks(void) { /* raw 32728.5 Hz ticks (1024 bus cycles each) */
    timer_poll();
    return sTicks;
}
u64 svcGetSystemTick(void) { /* 3DS tick: 268111856 Hz */
    timer_poll();
    return ticks_scale(sTicks, 268111856u, 8192u, 4080u);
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

unsigned dsi_heap_free(void) { /* free blocks inside the heap + what it has not grown into yet */
    return (unsigned)mallinfo().fordblks + (unsigned)(getHeapLimit() - getHeapEnd());
}

/* ---- audio: dsi_audio.c ---- */
void Port3ds_PumpAudioInLoad(void) {}

/* ---- input: N64 pad bits (CONT_*), D-pad as the analog stick for now ---- */
#ifdef DSI_AUTOKEYS
/* scripted keys for unattended tests: "at:keys:len;..." in VBlanks (60 per second) since boot, or with a leading '@'
 * in game frames (the pad is read once per frame): the same input on the same frames at any speed. */
static u32 autokeys(void) {
    extern unsigned dsi_vblank_count(void);
    static unsigned sReads;
    unsigned frame = dsi_vblank_count();
    const char *p = DSI_AUTOKEYS;
    if (*p == '@') p++, frame = sReads;
    sReads++;
    u32 k = 0;
    while (*p) {
        unsigned at = 0, len = 0;
        u32 keys = 0;
        while (*p >= '0' && *p <= '9') at = at * 10 + (unsigned)(*p++ - '0');
        if (*p == ':') p++;
        for (; *p && *p != ':'; p++) {
            switch (*p) {
            case 'A': keys |= KEY_A; break;
            case 'B': keys |= KEY_B; break;
            case 'S': keys |= KEY_START; break;
            case 'E': keys |= KEY_SELECT; break;
            case 'Z': keys |= KEY_L; break;
            case 'R': keys |= KEY_R; break;
            case 'X': keys |= KEY_X; break;
            case 'Y': keys |= KEY_Y; break;
            case 'U': keys |= KEY_UP; break;
            case 'D': keys |= KEY_DOWN; break;
            case 'L': keys |= KEY_LEFT; break;
            case 'G': keys |= KEY_RIGHT; break;
            }
        }
        if (*p == ':') p++;
        while (*p >= '0' && *p <= '9') len = len * 10 + (unsigned)(*p++ - '0');
        if (*p == ';') p++;
        if (frame >= at && frame < at + (len ? len : 1)) k |= keys;
    }
    return k;
}
#endif

/* Buttons pressed since the last update's poll: the N64 reads the pad every retrace, but here an update takes 3 to 5
 * of them and a quick press could start and end between two polls (on_vblank; dsi_panel_scan does it for touches). */
static vu32 sKeysTapped;
static u32 sKeysScanned;
static void keys_scan(void) {
    u32 now = keypadGetState();
    sKeysTapped |= now & ~sKeysScanned;
    sKeysScanned = now;
}

/* One axis of the D-pad while aiming: a small stick when the direction is pressed, 6 more per game frame it is held,
 * full at the 9th (the game takes 7 off as its dead zone and stops at 67). *run: frames held, below 0 left / down */
static signed char aim_axis(int dir, signed char *run) {
    if (*run * dir <= 0) *run = 0; /* released or turned around */
    if (*run * dir < 9) *run += dir;
    return *run == 0 ? 0 : 15 * dir + 6 * *run;
}

unsigned short PortInput_GetPad(signed char *outX, signed char *outY) {
    scanKeys();
    u32 k = keysHeld();
    int irq = enterCriticalSection();
    k |= sKeysTapped;
    sKeysTapped = 0;
    leaveCriticalSection(irq);
#ifdef DSI_AUTOKEYS
    k |= autokeys();
#endif
    signed char x = 0, y = 0;
    if (k & KEY_LEFT) x = -80;
    if (k & KEY_RIGHT) x = 80;
    if (k & KEY_UP) y = 80;
    if (k & KEY_DOWN) y = -80;
    {
        extern int gPortAiming; /* z_play.c sets it in each gameplay frame */
        static signed char sRunX, sRunY;
        int aim = gPortAiming;
        gPortAiming = 0;
        if (aim == 1) x = aim_axis((x > 0) - (x < 0), &sRunX);
        else sRunX = 0;
        if (aim) y = aim_axis((y > 0) - (y < 0), &sRunY);
        else sRunY = 0;
    }
    unsigned short b = 0;
    {
        /* while the ocarina takes notes the D-pad is the C buttons, as the arrows on the staff, instead of the stick
         * (which bends the pitch: a bent note spoils a song); set in free play, taught songs and the games alike */
        extern u8 sIsOcarinaInputEnabled; /* game/src/audio/game/general.c */
        if (sIsOcarinaInputEnabled) {
            if (k & KEY_UP) b |= 0x0008;
            if (k & KEY_DOWN) b |= 0x0004;
            if (k & KEY_LEFT) b |= 0x0002;
            if (k & KEY_RIGHT) b |= 0x0001;
            x = y = 0;
        }
    }
    if (k & KEY_A) b |= 0x8000;      /* A */
    if (k & KEY_B) b |= 0x4000;      /* B */
    if (k & KEY_L) b |= 0x2000;      /* Z */
    if (k & KEY_START) b |= 0x1000;  /* START */
    if (k & KEY_R) b |= 0x0010;      /* R */
    if (k & KEY_X) b |= 0x0001;      /* C-right */
    if (k & KEY_Y) b |= 0x0002;      /* C-left */
    if (k & KEY_SELECT) b |= 0x0004; /* C-down */
    {
        extern unsigned short dsi_panel_poll(void);
#ifdef DSI_SLOW /* debug: the time of each frame by cause (dsi_gfx.c) */
        extern u32 gDsiSlow[8];
        u32 t0 = prof_clock();
#endif
        b |= dsi_panel_poll(); /* touch panel: VIEW (C-up), C buttons, pause tabs (START) */
#ifdef DSI_SLOW
        gDsiSlow[5] += prof_clock() - t0;
#endif
        extern int dsi_panel_stick(signed char *x, signed char *y);
        dsi_panel_stick(&x, &y); /* the panel's stick, while touched, goes before the D-pad */
    }
    if (outX) *outX = x;
    if (outY) *outY = y;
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
int gPortAiming = 0;
s8 gPortCamX = 0, gPortCamY = 0;

/* ---- features not ported yet ---- */
u16 PortZBuf_Read(s32 x, s32 y) { (void)x; (void)y; return 0xFFFC; } /* far plane */
/* PreRender framebuffer save (pause background): a DS display capture (renderer/src/gfx_nds.c) */
void Port3ds_CaptureFrame5551(void *dst) {
#ifdef DSI_NO_CAPTURE /* test switch: no display capture (pause background left undrawn) */
    (void)dst;
#else
    extern void gfx_capture_request(const void *dst, unsigned bytes);
    gfx_capture_request(dst, 320 * 240 * 2);
#endif
}
/* DMA destinations and rewritten buffers (font glyph slots reuse the same addresses per message) */
void gfx_texture_cache_invalidate_range(const void *start, u32 size) {
    extern void gfx_nds_invalidate_range(const void *start, uint32_t size);
    gfx_nds_invalidate_range(start, size);
}
/* object vertices the game rewrites in place: not kept by the geometry cache */
void Port_VerticesRewritten(const void *start, u32 size) {
#ifdef OBJ_CACHE
    extern void obj_volatile_range(uintptr_t lo, uintptr_t hi);
    obj_volatile_range((uintptr_t)start, (uintptr_t)start + size);
#endif
    (void)start, (void)size;
}

/* ---- assets come from the VROM image only: no natively linked asset map ---- */
typedef struct { void *romStart, *romEnd, *native; } VromMapEntry;
VromMapEntry gVromMap[1];
u32 gVromMapCount = 0;

/* ---- frame pacing: one game update lasts at least R_UPDATE_RATE retraces, as on N64 ---- */
static volatile u32 sVBlanks;
static void on_vblank(void) {
    sVBlanks++;
    keys_scan();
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

/* ---- lid and power button ----
 * The ARM7 sees the lid closed for 20 retraces and orders a sleep; both CPUs, the screens and the sound stop when
 * the ARM9 takes the order in pmMainLoop. It does so here, once per update: never inside a load or a card access. */
static void on_sleep(void *user, PmEvent event) {
    extern void dsi_audio_sleep(void);
    (void)user;
    if (event == PmEvent_OnSleep) {
        dsi_audio_sleep();
        timer_poll();
    } else if (event == PmEvent_OnWakeup) {
        sLast = TIMER_DATA(0); /* the game's clock goes on from before the sleep; no retraces were counted in it */
    }
}
/* The power button (a tap; held, the ARM7 switches the console off itself): what the game has saved goes to the card
 * and the program ends. calico then starts the loader's stub, or resets to the DSi menu when there is none. */
static void power_exit(void) {
    extern void dsi_audio_sleep(void), PortSram_FlushNow(void);
    PortSram_FlushNow();
    dsi_audio_sleep();
    exit(0);
}
void dsi_power_poll(void) {
    extern int PortSram_Pending(void), gfx_skip_blocked(void);
    extern volatile int ge_nds_vblank_pending;
    static PmEventCookie sCookie;
    if (!sCookie.handler) pmAddEventHandler(&sCookie, on_sleep, NULL); /* once: twice would loop its list */
    int closed = (keypadGetState() & KEY_LID) != 0;
    int leave = pmShouldReset();
    if (closed && !leave && (PortSram_Pending() || gfx_skip_blocked())) return; /* to finish first: next update */
    if (closed || leave) {
        while (ge_nds_vblank_pending) swiWaitForVBlank(); /* the frame sent, its uploads done */
    }
    if (leave) power_exit();
    pmSetSleepAllowed(closed); /* open again: an order still waiting is dropped */
    pmMainLoop();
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
static u32 sPaceLast;
/* wait until `n` retraces have passed since the last pace (n <= 0: no wait, frame skip catching up) */
static void pace_n(int n) {
    extern void dsi_panel_scan(void);
    dsi_panel_scan(); /* touch panel taps between updates */
    while ((int)(sVBlanks - sPaceLast) < n) {
        swiWaitForVBlank();
        dsi_panel_scan();
    }
    sPaceLast = sVBlanks;
}
void dsi_pace(int rate) {
    if (rate < 1) rate = 1;
    if (rate > 6) rate = 6;
    pace_n(rate);
}
/* frame skip (dsi_gfx.c): the update's budget is R_UPDATE_RATE minus the retraces the game is behind */
void dsi_pace_budget(int n) {
    pace_n(n);
}
unsigned dsi_vblank_count(void) {
    return sVBlanks;
}

#ifdef DSI_DIAG
/* Hardware test build: where the ARM9 is (gDsiStage, set along the frame), the game frame count and the lowest
 * free DTCM stack seen, drawn at the top left of the touch panel by the VBlank worker (gfx_nds.c) each retrace.
 * A freeze leaves the last stage on screen; numbers that stop changing altogether mean the interrupts stopped. */
volatile unsigned char gDsiStage;
volatile unsigned gDsiDiagFrames;
static const unsigned short kDigit[10] = {0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9,
                                          0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF}; /* 3x5, row-major, MSB first */
static void diag_num(int x, unsigned v, int digits) {
    vu16 *fb = (vu16 *)BG_GFX_SUB;
    for (int d = digits - 1; d >= 0; d--, v /= 10) {
        unsigned g = kDigit[v % 10];
        for (int r = 0; r < 12; r++) /* 2x scale, a black row above and below */
            for (int c = 0; c < 8; c += 2) {
                int on0 = r >= 1 && r < 11 && c / 2 < 3 && (g >> (14 - ((r - 1) / 2) * 3 - c / 2)) & 1;
                int on1 = r >= 1 && r < 11 && c / 2 < 3 && (g >> (14 - ((r - 1) / 2) * 3 - c / 2)) & 1;
                /* palette 215: white, 0: black (dsi_panel.c 6x6x6 cube) */
                fb[(r * 256 + x + d * 8 + c) / 2] = (u16)((on0 ? 215 : 0) | (on1 ? 215 : 0) << 8);
            }
    }
}
/* ROM reads (game/port/src/dma_shim.c): linked with --wrap=fread in DSI_DIAG builds (dsi/Makefile) */
size_t __real_fread(void *p, size_t s, size_t n, FILE *f);
size_t __wrap_fread(void *p, size_t s, size_t n, FILE *f) {
    unsigned char st = gDsiStage;
    gDsiStage = 90;
    size_t r = __real_fread(p, s, n, f);
    gDsiStage = st;
    return r;
}
void dsi_diag_vblank(void) {
    extern int dsi_panel_on;
    extern unsigned dsi_stack_free(void);
    static unsigned sMinFree = ~0u, sTick;
    if (!dsi_panel_on) return;
    if ((sTick++ & 15) == 0) {
        unsigned f = dsi_stack_free();
        if (f < sMinFree) sMinFree = f;
    }
    diag_num(0, gDsiStage, 2);
    diag_num(24, gDsiDiagFrames, 5);
    diag_num(72, sMinFree == ~0u ? 0 : sMinFree, 5);
}
#endif
unsigned gDsiFramesDropped;
