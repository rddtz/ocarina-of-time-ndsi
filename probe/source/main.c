/*
 * M0 hardware probe: reports DSi mode, ARM9 clock and per-frame time while
 * running a tunable software-float workload and a spinning cube on the GE.
 * Results go to the bottom screen and, when the SD mounts, to
 * /oot-ndsi/m0probe.txt (one line per 60-frame window).
 */
#include <nds.h>
#include <fat.h>
#include <stdio.h>
#include <sys/stat.h>

#include "frame_stats.h"

#define WINDOW_FRAMES 60
#define LOAD_STEP 10000u
#define LOG_DIR "/oot-ndsi"
#define LOG_PATH LOG_DIR "/m0probe.txt"

static volatile float sSink;

/* Emulated float, like the game logic: the ARM946E-S has no FPU. */
static void run_load(uint32_t iters) {
    volatile float a = 1.0001f, b = 0.9999f, acc = 0.0f;
    for (uint32_t i = 0; i < iters; i++) {
        acc = acc * b + a;
    }
    sSink = acc;
}

static void draw_cube(int angle) {
    static const v16 v[8][3] = {
        {floattov16(-0.5f), floattov16(-0.5f), floattov16(-0.5f)},
        {floattov16(0.5f), floattov16(-0.5f), floattov16(-0.5f)},
        {floattov16(0.5f), floattov16(0.5f), floattov16(-0.5f)},
        {floattov16(-0.5f), floattov16(0.5f), floattov16(-0.5f)},
        {floattov16(-0.5f), floattov16(-0.5f), floattov16(0.5f)},
        {floattov16(0.5f), floattov16(-0.5f), floattov16(0.5f)},
        {floattov16(0.5f), floattov16(0.5f), floattov16(0.5f)},
        {floattov16(-0.5f), floattov16(0.5f), floattov16(0.5f)},
    };
    static const u8 tri[12][3] = {
        {0, 1, 2}, {0, 2, 3}, {4, 6, 5}, {4, 7, 6}, {0, 4, 5}, {0, 5, 1},
        {3, 2, 6}, {3, 6, 7}, {1, 5, 6}, {1, 6, 2}, {0, 3, 7}, {0, 7, 4},
    };
    static const u16 col[6] = {RGB15(31, 0, 0), RGB15(0, 31, 0), RGB15(0, 0, 31),
                               RGB15(31, 31, 0), RGB15(0, 31, 31), RGB15(31, 0, 31)};

    glPushMatrix();
    glTranslatef32(0, 0, floattof32(-2.5f));
    glRotateYi(angle);
    glRotateXi(angle >> 1);
    glPolyFmt(POLY_ALPHA(31) | POLY_CULL_BACK);
    glBegin(GL_TRIANGLES);
    for (int t = 0; t < 12; t++) {
        glColor(col[t >> 1]);
        for (int k = 0; k < 3; k++) {
            const v16 *p = v[tri[t][k]];
            glVertex3v16(p[0], p[1], p[2]);
        }
    }
    glEnd();
    glPopMatrix(1);
}

static void init_3d(void) {
    videoSetMode(MODE_0_3D);
    glInit();
    glEnable(GL_ANTIALIAS);
    glClearColor(2, 2, 6, 31);
    glClearPolyID(63);
    glClearDepth(0x7FFF);
    glViewport(0, 0, 255, 191);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(70, 256.0 / 192.0, 0.1, 40);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

static int log_line(int dsi, int mhz, const FrameStats *s, const FrameStats *w, uint32_t load) {
    FILE *f = fopen(LOG_PATH, "a");
    if (!f) return 0;
    fprintf(f,
            "dsi=%d clk=%d n=%lu min=%lu avg=%lu max=%lu over=%lu "
            "wmin=%lu wavg=%lu wmax=%lu wover=%lu load=%lu\n",
            dsi, mhz, (unsigned long)s->n, (unsigned long)s->min_us, (unsigned long)fs_avg_us(s),
            (unsigned long)s->max_us, (unsigned long)s->over_budget, (unsigned long)w->min_us,
            (unsigned long)fs_avg_us(w), (unsigned long)w->max_us, (unsigned long)w->over_budget,
            (unsigned long)load);
    fclose(f);
    return 1;
}

static void print_ms(const char *label, uint32_t us) {
    iprintf("%s %lu.%03lu ms\n", label, (unsigned long)(us / 1000), (unsigned long)(us % 1000));
}

int main(void) {
    int dsi = isDSiMode() ? 1 : 0;
    if (dsi) setCpuClock(true);
    int mhz = (dsi && (REG_SCFG_CLK & 1)) ? 134 : 67;

    lcdMainOnTop();
    init_3d();
    consoleDemoInit();
    cpuStartTiming(0);

    int sd = fatInitDefault();
    if (sd) mkdir(LOG_DIR, 0777);

    /* stats: vblank-to-vblank period (steps of ~16.7 ms).
     * work: load + draw + GE submit only, the number to compare with 50 ms. */
    FrameStats stats, work;
    fs_reset(&stats);
    fs_reset(&work);
    uint32_t load = 0;
    int angle = 0;
    uint32_t prev = cpuGetTiming();

    for (;;) {
        scanKeys();
        uint32_t down = keysDown();
        if (down & KEY_UP) load += LOAD_STEP;
        if ((down & KEY_DOWN) && load >= LOAD_STEP) load -= LOAD_STEP;

        run_load(load);
        draw_cube(angle);
        angle += 64;
        glFlush(0);
        fs_add(&work, fs_ticks_to_us(fs_ticks_delta(prev, cpuGetTiming()), BUS_CLOCK));
        swiWaitForVBlank();

        uint32_t now = cpuGetTiming();
        fs_add(&stats, fs_ticks_to_us(fs_ticks_delta(prev, now), BUS_CLOCK));
        prev = now;

        if (stats.n == WINDOW_FRAMES) {
            int logged = sd ? log_line(dsi, mhz, &stats, &work, load) : 0;
            consoleClear();
            iprintf("OoT DSi - M0 probe\n\n");
            iprintf("DSI: %s\n", dsi ? "YES" : "NO");
            iprintf("CPU: %dMHZ\n", mhz);
            iprintf("SD:  %s\n\n", logged ? "OK" : "FAIL");
            iprintf("frames: %lu\n", (unsigned long)stats.n);
            iprintf("period (vblank to vblank)\n");
            print_ms(" min:", stats.min_us);
            print_ms(" avg:", fs_avg_us(&stats));
            print_ms(" max:", stats.max_us);
            iprintf("work (load + draw)\n");
            print_ms(" min:", work.min_us);
            print_ms(" avg:", fs_avg_us(&work));
            print_ms(" max:", work.max_us);
            iprintf(" over 50ms: %lu\n\n", (unsigned long)work.over_budget);
            iprintf("load: %lu iters\n", (unsigned long)load);
            iprintf("UP/DOWN: load +/- %u\n", LOAD_STEP);
            fs_reset(&stats);
            fs_reset(&work);
            /* Realign to a vblank so the slow log/print does not leave a
             * partial first frame in the next window. */
            swiWaitForVBlank();
            prev = cpuGetTiming();
        }
    }
}
