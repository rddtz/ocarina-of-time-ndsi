/* Game graphics task -> the DS renderer (renderer/src/gfx_nds.c). Replaces the
 * weak PortGfx_RunTask of game/port/src/sched_shim.c. */
#include "ultra64.h"
#include "gfx_nds.h"

extern void PortDbgX(const char *label, unsigned val);
extern void PortDbg(const char *s);

void PortGfx_RunTask(OSTask *task) {
    static int sInit;
    static unsigned sFrames;
    if (!sInit) {
        gfx_init();
        sInit = 1;
    }
    {
        extern int ge_nds_dump_rects;
        if (sFrames == 400) ge_nds_dump_rects = 24;
    }
    gfx_start_frame();
    gfx_run((union Gfx *)task->t.data_ptr);
    gfx_end_frame(); /* waits for VBlank */
    if ((++sFrames % 60) == 1) {
        unsigned hits, misses, fails;
        gfx_tex_stats(&hits, &misses, &fails);
        PortDbgX("gfx frame", sFrames);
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
