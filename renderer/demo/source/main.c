/* M1a renderer demo: a lit cube display list through the F3DEX2 decoder. */
#include <nds.h>
#include <stdio.h>

#include "gfx_nds.h"
#include "scene.h"

int main(void) {
    if (isDSiMode()) setCpuClock(true);
    lcdMainOnTop();
    videoSetMode(MODE_0_3D);
    glInit();
    glClearColor(2, 2, 6, 31);
    glClearPolyID(63);
    glClearDepth(0x7FFF);
    glViewport(0, 0, 255, 191);
    consoleDemoInit();
    gfx_init();

    float angle = 0.0f;
    for (int frame = 0;; frame++) {
        gfx_start_frame();
        gfx_run(scene_build(angle));
        gfx_end_frame();
        swiWaitForVBlank();
        angle += 0.03f;
        if ((frame & 31) == 0) {
            consoleClear();
            iprintf("OoT DSi - M1a renderer demo\n\n");
            iprintf("tris:   %u\n", gfx_tri_count());
            iprintf("errors: %u\n", gfx_error_count());
        }
    }
}
