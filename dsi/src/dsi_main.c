/* DSi entry point: boots the game like game/port/src/3ds_main.c, on libnds. */
#include <nds.h>
#include <fat.h>
#include <stdio.h>

/* DSi mode mounts the SD card as sd:, DS mode (DLDI) as fat: */
static const char *const kRomPaths[] = {"sd:/oot/oot_dsi.vrom", "fat:/oot/oot_dsi.vrom"};

extern void PortDma_Init(const char *romPath);
extern void Locale_Init(void);
extern void Main(void *arg);
extern void Graph_ThreadEntry(void *arg);
extern int gViConfigModeType;
extern void dsi_stderr_init(void *f);

static void halt(const char *msg) {
    iprintf("\n%s\n", msg);
    for (;;) swiWaitForVBlank();
}

int main(void) {
    setCpuClock(true);
    consoleDemoInit();
    dsi_stderr_init(stderr);
    iprintf("OoT DSi booting\n");
    if (!fatInitDefault()) halt("SD card not found");
    const char *rom = 0;
    for (unsigned i = 0; i < sizeof(kRomPaths) / sizeof(kRomPaths[0]) && !rom; i++) {
        FILE *f = fopen(kRomPaths[i], "rb");
        if (f) {
            fclose(f);
            rom = kRomPaths[i];
        }
    }
    if (!rom) halt("missing /oot/oot_dsi.vrom on the SD card");
    iprintf("assets: %s\n", rom);
    PortDma_Init(rom);
    Locale_Init();
    gViConfigModeType = 0;
    iprintf("Main()\n");
    Main(0);
    iprintf("graph loop\n");
    Graph_ThreadEntry(0);
    halt("graph loop exited");
    return 0;
}
