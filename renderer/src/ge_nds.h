#ifndef GE_NDS_H
#define GE_NDS_H

#include "ge_backend.h"

/* GeBackend drawing on the DS geometry engine through libnds. */
const GeBackend *ge_nds_backend(void);
extern int ge_nds_vram_banks; /* set to 4 before ge_nds_init for 512K of textures (banks A-D) */
/* VRAM banks and the A5I3 palette; call once after glInit */
void ge_nds_init(void);
/* Copies queued texture uploads to VRAM; call right after VBlank (end_frame does). */
void ge_nds_tex_sync(void);
int ge_nds_queue_dropped(void);
/* Display capture of the 3D output of the frame flushed next into bank D (texture VRAM 384K-512K): that frame
 * and the next one must keep their textures below 384K. capture_pixels: the 256x192 BGR555 image (bit 15 set
 * where 3D was drawn) once complete, else NULL; capture_release maps bank D back as texture VRAM. */
#define GE_NDS_CAP_VRAM_OFF (384u * 1024u)
void ge_nds_capture_arm(void);
const uint16_t *ge_nds_capture_pixels(void);
void ge_nds_capture_release(void);
/* peak polygon RAM, peak vertex RAM, overflowed frames since the last call */
void ge_nds_ram_take(unsigned out[3]);
/* polygon and vertex RAM the last frame shown used, all of it */
void ge_nds_ram_used(unsigned out[2]);
extern int ge_nds_ram_full; /* set when a frame overflowed them (what was drawn last, the HUD, is missing) */
/* latest scanline seen at the end of the VBlank texture copy since the last call */
unsigned ge_nds_sync_line_take(void);

int32_t ge_nds_sky_scale(void);
void ge_nds_sky_end(void);

#ifdef GEO_CACHE
/* the backend state a cached block leaves behind (geo_cache.c) */
typedef struct {
    int cull, alpha, poly_fog, poly_equal, depth_mode;
    int32_t depth;
    int32_t mv[16];
    uint32_t texparam, pltt;
} GeNdsState;
void ge_nds_state_get(GeNdsState *s);
void ge_nds_state_set(const GeNdsState *s);
unsigned ge_nds_poly_world_take(unsigned n);
void ge_nds_rec_triangle(void *ctx, const GeVtx *a, const GeVtx *b, const GeVtx *c);
int ge_nds_dma_busy(void);
void ge_nds_dma_wait(void);
void ge_nds_dma_send(const uint32_t *w, uint32_t n);
void ge_nds_dc_flush(const void *p, uint32_t bytes);
#define GE_POLY_ID_WORLD 48 /* ge_nds.c POLY_ID_WORLD */
#endif

#endif
