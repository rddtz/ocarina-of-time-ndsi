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
/* latest scanline seen at the end of the VBlank texture copy since the last call */
unsigned ge_nds_sync_line_take(void);

#endif
