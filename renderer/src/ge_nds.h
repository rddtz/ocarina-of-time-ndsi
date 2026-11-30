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
/* peak polygon RAM, peak vertex RAM, overflowed frames since the last call */
void ge_nds_ram_take(unsigned out[3]);
/* latest scanline seen at the end of the VBlank texture copy since the last call */
unsigned ge_nds_sync_line_take(void);

#endif
