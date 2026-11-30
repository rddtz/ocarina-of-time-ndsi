/* Game graphics task -> the DS renderer (renderer/src/gfx_nds.c). Replaces the
 * weak PortGfx_RunTask of game/port/src/sched_shim.c. */
#include "ultra64.h"
#include "gfx_nds.h"

extern void PortDbgX(const char *label, unsigned val);
extern void PortDbg(const char *s);
extern void dsi_pace_init(void);
extern void dsi_pace(int rate);
extern unsigned dsi_vblank_count(void);
extern void *gRegEditor;

/* R_UPDATE_RATE = SREG(30), read like game/port/src/3ds_main.c does */
static int update_rate(void) {
    return gRegEditor ? *(short *)((char *)gRegEditor + 0x14 + 126 * 2) : 3;
}

void PortGfx_RunTask(OSTask *task) {
    static int sInit;
    static unsigned sFrames;
    if (!sInit) {
        gfx_init();
        dsi_pace_init();
        sInit = 1;
    }
    {
        extern int ge_nds_dump_rects;
        if (sFrames == 400) ge_nds_dump_rects = 24;
    }
    gfx_start_frame();
    gfx_run((union Gfx *)task->t.data_ptr);
    gfx_end_frame(); /* waits for VBlank */
    dsi_pace(update_rate());
    if ((++sFrames % 60) == 1) {
        unsigned hits, misses, fails;
        gfx_tex_stats(&hits, &misses, &fails);
        static unsigned sLastVbl;
        unsigned vbl = dsi_vblank_count();
        PortDbgX("gfx frame", sFrames);
        PortDbgX(" vblanks/60 frames", vbl - sLastVbl); /* 180 = full N64 speed (20 updates/s) */
        sLastVbl = vbl;
        PortDbgX(" tris", gfx_tri_count());
        PortDbgX(" errors", gfx_error_count());
        PortDbgX(" tex miss", misses);
        PortDbgX(" tex fail", fails);
        {
            unsigned fd, fp, fv;
            gfx_tex_fail_detail(&fd, &fp, &fv);
            PortDbgX("  decode", fd);
            PortDbgX("  pack", fp);
            PortDbgX("  vram", fv);
        }
    }
}
