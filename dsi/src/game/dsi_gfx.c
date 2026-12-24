#include <string.h>
/* Game graphics task -> the DS renderer (renderer/src/gfx_nds.c). Replaces the
 * weak PortGfx_RunTask of game/port/src/sched_shim.c. */
#include "ultra64.h"
#include "save.h"
#include "gfx_nds.h"
#include "buffers.h"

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

static u32 sRenderTicks, sGameTicks; /* OSTime units (46.875 MHz) */

/* Frame skip, as game/port/src/3ds_main.c (Port3ds_PaceFrame) does it on the Old 3DS: on the N64 a frame that
 * takes too long slows the game down. While the game is more than half an update behind the N64's schedule (one
 * update every R_UPDATE_RATE retraces), an update is not drawn: its logic and audio still run and the screen keeps
 * the previous frame. Never two in a row, never a frame the game reads back (pause background capture), and the
 * time owed is made up by not waiting for it (capped at two updates: a scene load is not made up with a burst of
 * skipped frames). gDsiFrameSkip: 0 off (default), 1 on (dsi_main.c: sd:/oot/settings.txt frameskip=1). */
extern int gDsiFrameSkip;
static int sBehindVbl, sSkippedLast;
static u32 sPumpCycles; /* bus cycles of the audio updates: driver and mixer, for the stats */
static unsigned sDrawn; /* updates drawn, for the stats */

/* settings.txt fps=1: every 20 updates, updates per second and the CPU's ms per update (logic, audio, render; no
 * waits) for the bottom screen (dsi_panel.c) */
extern int gDsiShowFps;
extern char gDsiFpsText[12];
extern int siprintf(char *s, const char *fmt, ...);
static void show_fps(u32 busy) {
    static u32 sBusy;
    static unsigned sN, sVbl;
    unsigned now;
    sBusy += busy;
    if (++sN < 20) return;
    now = dsi_vblank_count();
    if (now != sVbl) {
        unsigned fps10 = sN * 5983 / ((now - sVbl) * 10);
        siprintf(gDsiFpsText, "%u.%u %u", fps10 / 10, fps10 % 10, (unsigned)(sBusy / sN / 46875));
    }
    sBusy = sN = 0;
    sVbl = now;
}

#ifdef DSI_WORST /* debug: of the 1200 frames from DSI_WORST on, those that took longest to render, and why (stats log) */
static struct { u32 us, frame, recs, drops, texs, prof[8], bake[7]; } sWorst[8]; /* prof: gfx_prof_peek, bake: tri_bake_dbg */
static unsigned sWorstN, sWorstOver, sWorstOver50; /* frames seen, over 30 ms, over 50 ms */
static void worst_note(u32 us, u32 frame) {
    extern void gfx_prof_peek(unsigned out[8]);
    extern unsigned tri_bake_dbg[7];
    static unsigned sBaked;
    static unsigned sRecs, sDrops, sTexs, sProf[8];
    unsigned prof[8];
    unsigned h, m, f, recs = 0, drops = 0, i, k = 0;
#ifdef OBJ_CACHE
    extern unsigned obj_stats[12];
    recs = obj_stats[2] + obj_stats[3], drops = obj_stats[4];
#endif
    gfx_tex_stats(&h, &m, &f);
    gfx_prof_peek(prof);
    if (frame >= DSI_WORST && frame < DSI_WORST + 1200) {
        sWorstN++, sWorstOver += us > 30000, sWorstOver50 += us > 50000;
        for (i = 1; i < 8; i++)
            if (sWorst[i].us < sWorst[k].us) k = i;
        if (us > sWorst[k].us) {
            sWorst[k].us = us, sWorst[k].frame = frame, sWorst[k].recs = recs - sRecs, sWorst[k].drops = drops - sDrops,
            sWorst[k].texs = m - sTexs;
            for (i = 0; i < 8; i++) sWorst[k].prof[i] = prof[i] >= sProf[i] ? prof[i] - sProf[i] : prof[i]; /* reset */
            memcpy(sWorst[k].bake, tri_bake_dbg, sizeof tri_bake_dbg);
            sWorst[k].bake[0] -= sBaked;
        }
    }
    memcpy(sProf, prof, sizeof sProf), sBaked = tri_bake_dbg[0];
    sRecs = recs, sDrops = drops, sTexs = m;
}
#endif

#ifdef DSI_SLOW /* debug: DSI_SLOW frames of the game from its frame 60 on: the time of each by cause, for a debugger to dump */
extern u32 (*rsp_prof_clock)(void);
u32 gDsiSlow[8];     /* bus cycles: 0 ROM file reads (1 count, 2 bytes), 3 DMAs with those, 4 overlay statics, 5 panel,
                      * 6 stats log, 7 sample loads (in the audio time) */
u32 gDsiSlowRead[2]; /* the largest read: address, bytes */
struct { u32 all, retraces, part[5], slow[8], read[2]; } gDsiSlowLog[DSI_SLOW] __attribute__((section(".twl_bss")));
static u32 sSlowPart[5]; /* 0 frame start (waits for the last frame's uploads), 1 render, 2 frame end, 3 pacing, 4 audio */
#define SLOW_PART(i, code) do { u32 t_ = rsp_prof_clock(); code; sSlowPart[i] += rsp_prof_clock() - t_; } while (0)
static void slow_note(void) { /* at the end of the pacing */
    static u32 sLast, sVbl, sN;
    u32 now = rsp_prof_clock(), vbl = dsi_vblank_count();
    if (++sN >= 60 && sN < 60 + DSI_SLOW) {
        gDsiSlowLog[sN - 60].all = now - sLast, gDsiSlowLog[sN - 60].retraces = vbl - sVbl;
        memcpy(gDsiSlowLog[sN - 60].part, sSlowPart, sizeof sSlowPart);
        memcpy(gDsiSlowLog[sN - 60].slow, gDsiSlow, sizeof gDsiSlow);
        memcpy(gDsiSlowLog[sN - 60].read, gDsiSlowRead, sizeof gDsiSlowRead);
    }
    memset(sSlowPart, 0, sizeof sSlowPart), memset(gDsiSlow, 0, sizeof gDsiSlow), memset(gDsiSlowRead, 0, sizeof gDsiSlowRead);
    sLast = now, sVbl = vbl;
}
#else
#define SLOW_PART(i, code) do { code; } while (0)
#endif

#ifdef DSI_DIAG /* hardware test builds: where the ARM9 is (dsi_platform.c dsi_diag_vblank) */
extern volatile unsigned char gDsiStage;
extern volatile unsigned gDsiDiagFrames;
#define DSI_STAGE(n) (gDsiStage = (n))
#else
#define DSI_STAGE(n) ((void)0)
#endif

void PortGfx_RunTask(OSTask *task) {
    static int sInit;
    static unsigned sFrames;
    if (!sInit) {
        gfx_init();
        gfx_nds_set_volatile_range(gGfxPools, sizeof(gGfxPools));
        dsi_pace_init();
        sInit = 1;
    }
    {
        extern int ge_nds_dump_rects, dsi_quiet;
        extern void dsi_screen_clear(void);
#ifndef DSI_RECT_DUMP
#define DSI_RECT_DUMP 0 /* a frame number: log that frame's 2D rects to the screen */
#endif
#ifdef DSI_MISS_DUMP /* a frame number: log the texture misses from there on */
        if (sFrames == DSI_MISS_DUMP) {
            extern int tex_cache_log_misses;
            dsi_quiet = 1;
            dsi_screen_clear();
            tex_cache_log_misses = 22;
        }
#endif
        if (DSI_RECT_DUMP && sFrames == DSI_RECT_DUMP) {
            dsi_quiet = 1; /* from here the screen shows the rect dump only */
            dsi_screen_clear();
            ge_nds_dump_rects = 22;
        }
    }
    {
        static u64 sLastEnd;
        u64 t0 = osGetTime();
        u32 busy = sLastEnd ? (u32)(t0 - sLastEnd) : 0;
        int rate = update_rate(), skip;
        if (sLastEnd) sGameTicks += (u32)(t0 - sLastEnd);
        if (rate < 1) rate = 1;
        if (rate > 6) rate = 6;
        skip = gDsiFrameSkip && !sSkippedLast && 2 * sBehindVbl > rate && !gfx_skip_blocked();
#ifdef PORT_FREEZE_AT /* picture tests (pic.patch): the frame held on screen is always drawn */
        {
            extern u32 gPortFreezeSwaps(void);
            if (gPortFreezeSwaps() + 1 == PORT_FREEZE_AT) skip = 0;
        }
#endif
        sSkippedLast = skip;
        if (!skip) {
            DSI_STAGE(20);
            SLOW_PART(0, gfx_start_frame());
            DSI_STAGE(30);
            SLOW_PART(1, gfx_run((union Gfx *)task->t.data_ptr));
            {
                u32 dt = (u32)(osGetTime() - t0);
                sRenderTicks += dt;
                busy += dt;
#ifdef DSI_WORST
                worst_note(dt / 47, sFrames);
#endif
            }
            DSI_STAGE(40);
            SLOW_PART(2, gfx_end_frame()); /* the VBlank worker does the rest */
            sDrawn++;
        }
        DSI_STAGE(50);
        if (gDsiFrameSkip) {
            extern void dsi_pace_budget(int n);
            static unsigned sStartVbl; /* when this update started (the last pace's end) */
            unsigned now;
            SLOW_PART(3, dsi_pace_budget(rate - sBehindVbl));
            now = dsi_vblank_count();
            if (sLastEnd) {
                sBehindVbl += (int)(now - sStartVbl) - rate;
                if (sBehindVbl < 0) sBehindVbl = 0;
                if (sBehindVbl > 2 * rate) sBehindVbl = 2 * rate;
            }
            sStartVbl = now;
        } else {
            SLOW_PART(3, dsi_pace(rate));
            sBehindVbl = 0;
        }
        DSI_STAGE(70);
        if (gDsiShowFps) show_fps(busy);
        sLastEnd = osGetTime();
#ifdef DSI_SLOW
        slow_note();
#endif
    }
    {
        /* the PadMgr thread never runs (synchronous model): feed it here, as 3ds_main.c does */
        extern void Port3ds_PumpInput(void);
        extern void Audio_PortEnsureNullChannels(void);
        extern void PortSram_Tick(void);
        extern void dsi_power_poll(void);
        extern void Port3ds_PumpAudio(void);
        static unsigned sPumpedVbl;
        unsigned due = dsi_vblank_count() - sPumpedVbl;
        Port3ds_PumpInput();
        Audio_PortEnsureNullChannels();
        /* one audio update per retrace elapsed, as the N64 audio thread runs; a gameplay frame takes 8-10
         * retraces on the DSi, so the cap must cover that or the sound has a gap every frame */
#ifdef AUDIO_HW
        enum { MAX_DUE = 20 }; /* no mixing: longer updates (a scene that fades in) can be covered too */
#else
        enum { MAX_DUE = 12 };
#endif
        if (!sPumpedVbl || due > MAX_DUE) due = sPumpedVbl ? MAX_DUE : 1;
        sPumpedVbl = dsi_vblank_count();
        DSI_STAGE(60);
        {
            extern u32 (*rsp_prof_clock)(void);
            u32 t0 = rsp_prof_clock ? rsp_prof_clock() : 0;
            SLOW_PART(4, while (due--) Port3ds_PumpAudio());
            if (rsp_prof_clock) sPumpCycles += rsp_prof_clock() - t0;
        }
        DSI_STAGE(80);
        PortSram_Tick();
        dsi_power_poll(); /* a closed lid sleeps here, the power button ends the program */
        DSI_STAGE(10); /* back to the game's logic */
#ifdef DSI_DIAG
        gDsiDiagFrames++;
#endif
    }
#ifdef DSI_SLOW
    gDsiSlow[6] -= rsp_prof_clock();
#endif
    #ifndef DSI_MISS_DUMP
#define DSI_MISS_DUMP 0x7fffffff
#endif
#ifndef DSI_QUIET /* 1: no stats screen, the bottom screen keeps debug logs */
#define DSI_QUIET 0
#endif
#ifdef DSI_PROF /* PC sampling from game frame DSI_PROF for 600 frames, then the hottest code (dsi/src/dsi_prof.c) */
    {
        extern void dsi_prof_start(void), dsi_prof_stop(void), dsi_prof_report(int lines);
        if (sFrames + 1 == DSI_PROF) dsi_prof_start();
        if (sFrames + 1 == DSI_PROF + 600) dsi_prof_stop();
        if (sFrames + 1 > DSI_PROF + 600 && (sFrames + 1) % 60 == 0) dsi_prof_report(16);
    }
#endif
    if ((++sFrames % 60) == 1 && !DSI_QUIET && !(DSI_RECT_DUMP && sFrames >= DSI_RECT_DUMP) && sFrames < DSI_MISS_DUMP) {
        unsigned hits, misses, fails;
        gfx_tex_stats(&hits, &misses, &fails);
        static unsigned sLastVbl;
        unsigned vbl = dsi_vblank_count();
        static unsigned sSumPr[7];
        static unsigned sCnt[4];
        unsigned sumVbl = vbl - sLastVbl, sumRender = sRenderTicks / 47 / 60, sumGame = sGameTicks / 47 / 60;
        PortDbgX("gfx frame", sFrames);
#ifdef DSI_FP_SELFTEST
        { /* float shortcut bit-exactness self-test (dsi_fptest.c) */
            extern void dsi_fp_selftest(void);
            dsi_fp_selftest();
        }
#endif
        PortDbgX(" vblanks/60 frames", sumVbl); /* 180 = full N64 speed (20 updates/s) */
        {
            static unsigned sDrawnLast;
            PortDbgX(" drawn/60 frames", sDrawn - sDrawnLast); /* the others skipped (frame skip) */
            sDrawnLast = sDrawn;
        }
        PortDbgX(" render us/frame", sumRender);
        PortDbgX(" game us/frame", sumGame);
        sRenderTicks = sGameTicks = 0;
        {
            unsigned pr[7]; /* bus cycles over 60 frames -> us per frame: / 33.5 / 60 */
            gfx_prof_take(pr);
            memcpy(sSumPr, pr, sizeof pr);
            PortDbgX("  vtx us", pr[0] / 2010);
            PortDbgX("  tri us", pr[1] / 2010);
            PortDbgX("  tex us", pr[2] / 2010);
            PortDbgX("  mtx us", pr[3] / 2010);
            PortDbgX("  list us", pr[4] / 2010);
            PortDbgX("  shade us", pr[5] / 2010);
            PortDbgX("  ge us", pr[6] / 2010);
            {
                unsigned n[3];
                gfx_counts_take(n);
                sCnt[0] = n[0] / 60, sCnt[1] = n[1] / 60, sCnt[2] = n[2] / 60;
                PortDbgX("  shades/frame", n[0] / 60);
                PortDbgX("  vtx/frame", n[1] / 60);
                PortDbgX("  cc compiles/frame", n[2] / 60);
            }
        }
        sLastVbl = vbl;
        PortDbgX(" tris", sCnt[3] = gfx_tri_count());
        {
            extern void ge_nds_ram_take(unsigned out[3]);
            unsigned g[3];
            ge_nds_ram_take(g);
            PortDbgX(" poly ram peak", g[0]);
            PortDbgX(" vtx ram peak", g[1]);
            PortDbgX(" ram overflows", g[2]);
            {
                extern unsigned ge_nds_sync_line_take(void);
                PortDbgX(" tex sync line", ge_nds_sync_line_take());
            }
        }
        PortDbgX(" errors", gfx_error_count());
        {
            extern void gfx_dbg_detail(unsigned out[6]);
            unsigned d[6];
            gfx_dbg_detail(d);
            PortDbgX("  bad addr", d[0]);
            PortDbgX("  tri oob", d[1]);
            PortDbgX("  unk ops", d[2]);
            PortDbgX("  first unk op", d[3]);
            PortDbgX("  vram: no entry", d[4]);
            PortDbgX("  vram: no pal", d[5]);
            {
                extern u32 tex_cache_ws_peak;
                PortDbgX("  tex working set peak", tex_cache_ws_peak);
            }
        }
        {
            extern void tri_bake_take(unsigned out[4]);
            unsigned b[4];
            tri_bake_take(b);
            PortDbgX(" bake texels", b[0]);
            PortDbgX("  bakes", b[1]);
            PortDbgX("  skip 2-tile", b[2]);
            PortDbgX("  skip budget", b[3]);
        }
        {
            extern unsigned rsp_tp_stats[3];
            PortDbgX(" 2pass tris", rsp_tp_stats[0] / 60);
            PortDbgX("  1-texel states", rsp_tp_stats[1] / 60);
            PortDbgX("  rejected states", rsp_tp_stats[2] / 60);
            memset(rsp_tp_stats, 0, sizeof rsp_tp_stats);
        }
        {
            extern unsigned ge_nds_layer_stats[3];
            PortDbgX(" layer pieces", ge_nds_layer_stats[0] / 60);
            PortDbgX("  split/clipped", ge_nds_layer_stats[1] / 60);
            PortDbgX("  culled", ge_nds_layer_stats[2] / 60);
            memset(ge_nds_layer_stats, 0, sizeof ge_nds_layer_stats);
        }
#ifdef RSP_SEG6_COUNT
        { extern unsigned rsp_seg6_vtx, rsp_seg6_drop[4]; PortDbgX(" seg6 vtx loads/60f", rsp_seg6_vtx); rsp_seg6_vtx = 0;
          PortDbgX(" seg6 room", rsp_seg6_drop[0]); PortDbgX(" seg6 notex", rsp_seg6_drop[1]);
          PortDbgX(" seg6 a0", rsp_seg6_drop[2]); PortDbgX(" seg6 drawn", rsp_seg6_drop[3]); memset(rsp_seg6_drop, 0, 16); }
#endif
        PortDbgX(" tex miss", misses);
        {
            extern int gCurrentRegion;
            extern SaveContext gSaveContext;
            PortDbgX(" region", (unsigned)gCurrentRegion);
            PortDbgX(" language", (unsigned)gSaveContext.language);
        }
        PortDbgX(" tex fail", fails);
        {
            unsigned fd, fp, fv;
            gfx_tex_fail_detail(&fd, &fp, &fv);
            PortDbgX("  decode", fd);
            PortDbgX("  pack", fp);
            PortDbgX("  vram", fv);
        }
        {
            extern unsigned gDsiJpegMs;
            PortDbgX(" last jpeg ms", gDsiJpegMs);
        }
        { /* last: visible at the bottom of the log */
            extern u32 gDsiAudioUnderruns, gDsiAudioDrops, gDsiAudioCycles;
            PortDbgX("SUM vblanks/60f", sumVbl);
            PortDbgX("SUM render us", sumRender);
            PortDbgX("SUM game us", sumGame);
#ifdef DSI_SUM_PROF
            { /* benchmark: VBlanks over game frames 300..900 (60 VBlanks/s) */
              static unsigned sB0, sB1, sD0, sD1; /* sD: frames drawn over the same 600 updates */
              if (sFrames >= 300 && !sB0) sB0 = vbl;
              if (sFrames >= 900 && !sB1) sB1 = vbl;
              PortDbgX("BENCH vbl 300-900", sB1 ? sB1 - sB0 : 0);
              if (sFrames >= 300 && !sD0) sD0 = sDrawn;
              if (sFrames >= 900 && !sD1) sD1 = sDrawn;
              PortDbgX("BENCH drawn 300-900", sD1 ? sD1 - sD0 : 0); }
#endif
#ifdef DSI_SUM_PROF
            { static const char *nm[7] = { "SUM vtx", "SUM tri", "SUM tex", "SUM mtx", "SUM list", "SUM shade", "SUM ge" };
              int i; for (i = 0; i < 7; i++) PortDbgX(nm[i], sSumPr[i] / 2010);
              PortDbgX("SUM shades/vtx/cc/tris", sCnt[0] << 16 | sCnt[1]); PortDbgX("SUM cc/tris", sCnt[2] << 16 | sCnt[3]); }
#endif
#ifdef GEO_CACHE
            { extern unsigned geo_stats[10];
              PortDbgX("GEO blocks/tris per f", (geo_stats[0] / 60) << 16 | geo_stats[1] / 60);
              geo_stats[0] = geo_stats[1] = 0;
              PortDbgX("GEO recorded/aborted", geo_stats[2] << 16 | geo_stats[3]); PortDbgX("GEO relit per f", geo_stats[7] / 60); geo_stats[7] = 0;
              PortDbgX("GEO drops/texfail", geo_stats[8] << 16 | geo_stats[9]); PortDbgX("GEO recs/tiny", geo_stats[4] << 16 | geo_stats[5]); }
#endif
#ifdef OBJ_CACHE
            { extern unsigned obj_stats[12];
              PortDbgX("OBJ blocks/tris per f", (obj_stats[0] / 60) << 16 | obj_stats[1] / 60);
              PortDbgX("OBJ kept/not", obj_stats[2] << 16 | obj_stats[3]); PortDbgX("OBJ drops/texfail", obj_stats[4] << 16 | obj_stats[5]);
              PortDbgX("OBJ lost/cpulit per f", (obj_stats[6] / 60) << 16 | obj_stats[7] / 60);
              PortDbgX("OBJ amb/lights per f", (obj_stats[8] / 60) << 16 | obj_stats[9] / 60); PortDbgX("OBJ barriers", obj_stats[10]);
              obj_stats[0] = obj_stats[1] = obj_stats[6] = obj_stats[7] = obj_stats[8] = obj_stats[9] = 0; }
#endif
#ifdef RSP_GBI_AUDIT
            { /* display-list commands the decoder ignores or only partly supports, since boot (rsp_decode.c) */
              extern unsigned rsp_aud[], rsp_aud_op[256], rsp_aud_scissor[2], rsp_aud_last[8];
              extern const char *const rsp_aud_name[];
              static char sOpName[256][12];
              int i;
              for (i = 0; i < 28; i++) if (rsp_aud[i]) PortDbgX(rsp_aud_name[i], rsp_aud[i]);
              if (rsp_aud[0]) { PortDbgX("AUD scissor w0", rsp_aud_scissor[0]); PortDbgX("AUD scissor w1", rsp_aud_scissor[1]); }
              if (rsp_aud[7]) for (i = 0; i < 4; i++) PortDbgX("AUD lookat word", rsp_aud_last[i]);
              if (rsp_aud[4] | rsp_aud[26]) for (i = 4; i < 8; i++) PortDbgX("AUD flat cc/gm/l", rsp_aud_last[i]);
              for (i = 0; i < 256; i++)
                  if (rsp_aud_op[i]) { snprintf(sOpName[i], sizeof sOpName[i], "AUD op %02x", i); PortDbgX(sOpName[i], rsp_aud_op[i]); } }
#endif
#ifdef DSI_WORST
            { int i, j;
              PortDbgX("WORST frames", sWorstN); PortDbgX("WORST over 30 ms", sWorstOver); PortDbgX("WORST over 50 ms", sWorstOver50);
              for (i = 0; i < 8; i++) {
                  PortDbgX("WORST us", sWorst[i].us); PortDbgX("WORST  frame", sWorst[i].frame);
                  PortDbgX("WORST  recs/drops", sWorst[i].recs << 16 | sWorst[i].drops); PortDbgX("WORST  tex", sWorst[i].texs);
                  for (j = 0; j < 8; j++) PortDbgX("WORST   prof", j < 7 ? sWorst[i].prof[j] * 10 / 335 : sWorst[i].prof[j]);
                  for (j = 0; j < 7; j++) PortDbgX("WORST   bake", sWorst[i].bake[j]); } }
#endif
            PortDbgX(" audio us/frame", gDsiAudioCycles / 2010);
#ifdef AUDIO_HW
            {
                extern void dsi_audio_hw_stats(u32 out[4]);
                u32 q[4];
                dsi_audio_hw_stats(q);
                gDsiAudioUnderruns = q[0]; /* times the ARM7 had no tick to play and held the notes */
            }
#endif
            PortDbgX(" audio underruns", gDsiAudioUnderruns);
            PortDbgX(" audio drops", gDsiAudioDrops);
            PortDbgX(" audio driver+mix us/frame", sPumpCycles / 2010);
            sPumpCycles = 0;
            {
                extern unsigned dsi_heap_free(void);
                PortDbgX(" heap free", dsi_heap_free());
            }
#ifdef AUDIO_HW
            {
                extern u32 gAhwLoads, gAhwLoadBytes, gAhwNoRoom, gAhwStolen, gAhwLost, gAhwMaxNotes, gAhwClipped,
                    gAhwFull, gAhwCacheUsed, gAhwLoadCycles;
                extern void dsi_audio_hw_stats(u32 out[4]);
                u32 q[4];
                dsi_audio_hw_stats(q);
                PortDbgX(" ahw dry/skipped", q[0] << 16 | q[1]);
                PortDbgX(" ahw queued/busy", q[2] << 16 | q[3]);
                PortDbgX(" ahw loads", gAhwLoads);
                PortDbgX(" ahw load bytes", gAhwLoadBytes);
                PortDbgX(" ahw load us total", gAhwLoadCycles / 34);
                PortDbgX(" ahw cache used", gAhwCacheUsed);
                PortDbgX(" ahw no room/full", gAhwNoRoom << 16 | gAhwFull);
                PortDbgX(" ahw notes stolen/lost", gAhwStolen << 16 | gAhwLost);
                PortDbgX(" ahw max notes", gAhwMaxNotes);
                PortDbgX(" ahw clipped", gAhwClipped);
            }
#endif
            {
                extern u32 gDsiAudioPeak;
                PortDbgX(" audio peak", gDsiAudioPeak);
                gDsiAudioPeak = 0;
            }
#ifdef DSI_AUDIO_PROF /* microcode time per op (3DS ticks, 268 MHz) over 60 frames, the 8 largest */
            {
                extern int gPortPerfStagesOn;
                extern u64 gPortPerfAudOpTicks[32];
                extern u32 gDsiAudioSamples;
                int n, i;
                PortDbgX(" audio samples/frame", gDsiAudioSamples / 60); /* normalizes the costs below */
                {
                    extern unsigned dsi_stack_free(void);
                    PortDbgX(" dtcm stack free", dsi_stack_free());
                    {
                        extern u32 gPortAudioSpMin;
                        extern u8 *const gPortDmemDtcmEnd;
                        PortDbgX(" audio sp - dmem end", gPortAudioSpMin - (u32)gPortDmemDtcmEnd);
                    }
                }
                gDsiAudioSamples = 0;
                gPortPerfStagesOn = 1;
                for (n = 0; n < 8; n++) {
                    int best = 0;
                    for (i = 1; i < 32; i++)
                        if (gPortPerfAudOpTicks[i] > gPortPerfAudOpTicks[best]) best = i;
                    PortDbgX(" aop", (unsigned)best << 24 | (unsigned)(gPortPerfAudOpTicks[best] / 268 / 60));
                    gPortPerfAudOpTicks[best] = 0;
                }
                memset(gPortPerfAudOpTicks, 0, sizeof gPortPerfAudOpTicks);
            }
#endif
            gDsiAudioCycles = 0;
        }
    }
#ifdef DSI_SLOW
    gDsiSlow[6] += rsp_prof_clock();
#endif
}
