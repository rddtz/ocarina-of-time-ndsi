/* DSi entry point: boots the game like game/port/src/3ds_main.c, on libnds. */
#include <nds.h>
#include <fat.h>
#include <filesystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The asset image ships inside the .nds (NitroFS); a copy on the SD card (sd: on DSi, fat: via DLDI)
 * is used when the .nds was built without it. */
static const char *const kRomPaths[] = {"nitro:/oot/oot_dsi.vrom", "sd:/oot/oot_dsi.vrom", "fat:/oot/oot_dsi.vrom"};

/* Settings: the 3DS port's settings.txt mechanism (game/port/src/3ds_main.c, "key=value" lines), on the SD card
 * next to the asset image. frameskip=0/1 (dsi_gfx.c), fps=0/1 (updates per second and CPU ms per update, under the
 * rupees on the bottom screen); a missing file keeps the defaults.
 * DSI_FRAMESKIP=1 (GAME_EXTRA/NDS_EXTRA) builds a ROM with frame skip on by default. */
#ifndef DSI_FRAMESKIP
#define DSI_FRAMESKIP 0
#endif
int gDsiFrameSkip = DSI_FRAMESKIP;
#ifndef DSI_SHOW_FPS
#define DSI_SHOW_FPS 0
#endif
int gDsiShowFps = DSI_SHOW_FPS;
static const char *const kSettingsPaths[] = {"sd:/oot/settings.txt", "fat:/oot/settings.txt"};

static void load_settings(void) {
    char line[128];
    for (unsigned i = 0; i < sizeof(kSettingsPaths) / sizeof(kSettingsPaths[0]); i++) {
        FILE *f = fopen(kSettingsPaths[i], "r");
        if (!f) continue;
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "frameskip=", 10)) gDsiFrameSkip = atoi(line + 10) != 0;
            if (!strncmp(line, "fps=", 4)) gDsiShowFps = atoi(line + 4) != 0;
        }
        fclose(f);
        return;
    }
}

extern void PortDma_Init(const char *romPath);
extern void Locale_Init(void);
extern void Main(void *arg);
extern void Graph_ThreadEntry(void *arg);
extern int gViConfigModeType;
extern void Audio_ResetSfx(void);
extern void Audio_PortInitTables(void);
extern void Audio_Init(void);
extern void Audio_InitSound(void);
extern void dsi_stderr_init(void *f);
extern void dsi_log(const char *s);

static void say(const char *msg) {
    iprintf("%s\n", msg);
    dsi_log(msg);
}

static void halt(const char *msg) {
    say(msg);
    while (!pmShouldReset()) swiWaitForVBlank();
    exit(0); /* the power button */
}

/* DTCM bytes above the audio DMEM (at the bottom of the stack area, audio_microcode.c) the main stack has never
 * reached (painted at boot) */
unsigned dsi_stack_free(void) {
    extern unsigned char *const gPortDmemDtcmEnd;
    unsigned *p = (unsigned *)(((unsigned)gPortDmemDtcmEnd + 3) & ~3u), *e = p;
    while (*p == 0xA5A5A5A5u) p++;
    return (unsigned)((char *)p - (char *)e);
}
int main(void) {
    {
        extern unsigned __dtcm_bss_end[];
        unsigned *p = __dtcm_bss_end, *e = (unsigned *)__builtin_frame_address(0) - 64;
        while (p < e) *p++ = 0xA5A5A5A5u;
    }
#ifdef DSI_RAM_GARBAGE
    {
        /* debug: melonDS starts with zeroed RAM, a DSi after the launcher does not. Fill the free heap with
         * garbage so code that reads memory it never wrote fails here too. */
        unsigned n = 16u << 20, x = 0x12345678u;
        void *p = 0;
        while (n > 4096 && !(p = malloc(n))) n -= 4096;
        if (p) {
            unsigned *w = p, *e = (unsigned *)((char *)p + n);
            while (w < e) {
                x ^= x << 13, x ^= x >> 17, x ^= x << 5;
                *w++ = DSI_RAM_GARBAGE ? (unsigned)DSI_RAM_GARBAGE : x;
            }
            free(p);
        }
    }
#endif
    setCpuClock(true);
    /* top screen: 3D (the game), bottom screen: text console */
    lcdMainOnTop();
    videoSetMode(MODE_0_3D);
    glInit();
    glClearColor(0, 0, 0, 31);
    glClearPolyID(63);
    glClearDepth(0x7FFF);
    glViewport(0, 0, 255, 191);
    /* bottom screen console in bank H, so banks A-D (512K) can hold textures */
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
    defaultExceptionHandler(); /* a crash shows its registers instead of hanging silently */
    dsi_stderr_init(stderr);
    say("OoT DSi booting");
    /* the result also covers fat: (DLDI), absent on a DSi: try the files anyway */
    int fat_ok = fatInitDefault();
    int nitro_ok = nitroFSInit(NULL);
    char line[64];
    siprintf(line, "dsi %d fat %d nitro %d", isDSiMode() ? 1 : 0, fat_ok, nitro_ok);
    say(line);
    const char *rom = 0;
    for (unsigned i = 0; i < sizeof(kRomPaths) / sizeof(kRomPaths[0]) && !rom; i++) {
        FILE *f = fopen(kRomPaths[i], "rb");
        if (f) {
            fclose(f);
            rom = kRomPaths[i];
        }
    }
    if (!rom) halt("missing /oot/oot_dsi.vrom on the SD card");
    say(rom);
    load_settings();
    siprintf(line, "frameskip %d", gDsiFrameSkip);
    say(line);
    PortDma_Init(rom);
    {
        extern int ge_nds_vram_banks;
        ge_nds_vram_banks = 4;
    }
    Locale_Init();
    {
        extern int gCurrentRegion;
        extern void PortDbgX(const char *label, unsigned val);
        PortDbgX("region (1=JP 2=US 3=EU)", (unsigned)gCurrentRegion);
        {
            /* CPU clock check: 1M iterations of subs+bne (4 cycles each) timed in bus cycles: about 1M at
             * 133 MHz, 2M at 67 MHz (melonDS DSi mode: 1.0M) */
            extern void dsi_pace_init(void);
            extern uint32_t (*rsp_prof_clock)(void);
            dsi_pace_init();
            uint32_t t0 = rsp_prof_clock();
            unsigned n = 1000000;
            __asm__ volatile(".syntax unified\n1: subs %0, #1\n bne 1b" : "+l"(n) : : "cc");
            PortDbgX("bus cycles / 1M loops", rsp_prof_clock() - t0);
        }
    }
#ifdef DSI_DEBUG_CONSOLE
    {
        /* debug build: the bottom screen stays the log console, the minimap is drawn on the top screen like the N64 */
        extern int gPortMinimapOnBottom;
        gPortMinimapOnBottom = 0;
    }
#endif
    gViConfigModeType = 0;
    say("Main()");
    Main(0);
    /* as game/port/src/3ds_main.c: without these the SFX bank lists hold garbage and
     * Audio_StopSfx* walks them forever; Audio_Init sets up the audio heap and spec */
    Audio_ResetSfx();
    Audio_PortInitTables();
    Audio_Init();
    Audio_InitSound();
    say("audio init done");
    say("graph loop");
#ifndef DSI_DEBUG_CONSOLE
    {
        /* boot finished: the bottom screen becomes the touch panel (dsi_panel.c), as on the 3DS */
        extern void dsi_panel_init(void);
        dsi_panel_init();
    }
#endif
    Graph_ThreadEntry(0);
    halt("graph loop exited");
    return 0;
}
