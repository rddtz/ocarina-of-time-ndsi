/* M1b renderer demo: a lit cube with one N64 texture format per face, a
 * copy-mode TEXRECT and a FILLRECT, all through the F3DEX2 decoder.
 * A pauses the rotation. The bottom screen compares the GE clip coords of
 * two vertices (PosTest) with a float reference, in 20.12 raw. */
#include <nds.h>
#include <nds/arm9/postest.h>
#include <stdio.h>

#include "gfx_nds.h"
#include "scene.h"

static void show_vertex(float angle, int i) {
    int16_t p[3];
    int32_t want[4];
    scene_expect(angle, i, p, want);
    PosTest(p[0], p[1], p[2]);
    int32_t got[4] = {PosTestXresult(), PosTestYresult(), PosTestZresult(), PosTestWresult()};
    iprintf("v%d (%d,%d,%d)\n", i, p[0], p[1], p[2]);
    static const char axis[4] = {'x', 'y', 'z', 'w'};
    for (int k = 0; k < 4; k++)
        iprintf(" %c ge %9ld ref %9ld\n", axis[k], (long)got[k], (long)want[k]);
}

int main(void) {
    if (isDSiMode()) setCpuClock(true);
    lcdMainOnTop();
    videoSetMode(MODE_0_3D);
    glInit();
    glClearColor(4, 9, 7, 31); /* distinct from the ambient-only faces */
    glClearPolyID(63);
    glClearDepth(0x7FFF);
    glViewport(0, 0, 255, 191);
    consoleDemoInit();
    gfx_init();

    float angle = 0.0f;
    int paused = 0;
    for (int frame = 0;; frame++) {
        scanKeys();
        if (keysDown() & KEY_A) paused = !paused;

        gfx_start_frame();
        gfx_run(scene_build(angle));
        if ((frame & 31) == 0) {
            consoleClear();
            unsigned hits, misses, fails;
            gfx_tex_stats(&hits, &misses, &fails);
            iprintf("OoT DSi - M1b renderer demo\n");
            iprintf("tris: %u errors: %u %s\n", gfx_tri_count(), gfx_error_count(),
                    paused ? "PAUSED" : "(A=pause)");
            iprintf("tex hits %u misses %u fails %u\n\n", hits, misses, fails);
            iprintf("angle %ld mrad\n", (long)(angle * 1000.0f));
            show_vertex(angle, 0);
            show_vertex(angle, 6);
        }
        gfx_end_frame(); /* waits for VBlank */
        if (!paused) angle += 0.03f;
    }
}
