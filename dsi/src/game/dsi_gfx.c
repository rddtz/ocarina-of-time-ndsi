/* Game graphics task -> the DS renderer (renderer/src/gfx_nds.c). Replaces the
 * weak PortGfx_RunTask of game/port/src/sched_shim.c. */
#include "ultra64.h"
#include "gfx_nds.h"

void PortGfx_RunTask(OSTask *task) {
    static int sInit;
    if (!sInit) {
        gfx_init();
        sInit = 1;
    }
    gfx_start_frame();
    gfx_run((union Gfx *)task->t.data_ptr);
    gfx_end_frame(); /* waits for VBlank */
}
