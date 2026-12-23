/* Fresh static variables for an overlay the game loads again, like the N64's Overlay_Load (.data copied from ROM,
 * .bss zeroed): what game/port/src/overlay_statics.c does on the 3DS. The initial .data comes from the NitroFS file
 * tools/mkovlstatics.py writes after the link, not from a copy in RAM. */
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    u32 rom, data, dataSize, bss, bssSize, off;
} OvlStatics;

extern void Cutscene_ForgetNormalizedRange(void *start, void *end);
extern void gfx_texture_cache_invalidate_range(const void *start, u32 size);
extern void PortDbg(const char *s);

void PortOverlayStatics_Reset(uintptr_t vromStart) {
    static FILE *sFile;
    static OvlStatics *sTable;
    static u32 sCount;
    static int sTried;
    if (!sTried) {
        sTried = 1;
        sFile = fopen("nitro:/oot/ovl_statics.bin", "rb");
        if (sFile && fread(&sCount, 4, 1, sFile) == 1 && (sTable = malloc(sCount * sizeof(*sTable))) &&
            fread(sTable, sizeof(*sTable), sCount, sFile) != sCount) {
            free(sTable);
            sTable = NULL;
        }
        if (!sTable) PortDbg("[ovl] no ovl_statics.bin: overlay variables are not reset");
    }
    if (!sTable) return;
    u32 lo = 0, hi = sCount;
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (sTable[m].rom < vromStart) lo = m + 1;
        else hi = m;
    }
    if (lo == sCount || sTable[lo].rom != vromStart) return;
    const OvlStatics *o = &sTable[lo];
#ifdef DSI_SLOW /* debug: the time of each frame by cause (dsi_gfx.c) */
    extern u32 gDsiSlow[8], (*rsp_prof_clock)(void);
    u32 t0 = rsp_prof_clock();
#endif
    if (o->dataSize) {
        fseek(sFile, o->off, SEEK_SET);
        if (fread((void *)o->data, 1, o->dataSize, sFile) != o->dataSize) PortDbg("[ovl] read failed");
        Cutscene_ForgetNormalizedRange((void *)o->data, (void *)(o->data + o->dataSize));
        gfx_texture_cache_invalidate_range((void *)o->data, o->dataSize);
    }
    if (o->bssSize) memset((void *)o->bss, 0, o->bssSize);
#ifdef DSI_SLOW
    gDsiSlow[4] += rsp_prof_clock() - t0;
#endif
}
