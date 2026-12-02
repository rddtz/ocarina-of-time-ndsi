#ifndef GFX_NDS_H
#define GFX_NDS_H

/*
 * Renderer entry points with the shape the 3DS fork's main loop calls
 * (port/src/gfx/gfx_pc.h). Safe to include from libnds code: no gbi.h.
 */
union Gfx;

void gfx_init(void);
void gfx_start_frame(void);
void gfx_run(union Gfx *commands);
void gfx_end_frame(void); /* also waits for VBlank and copies textures */
unsigned gfx_tri_count(void);   /* triangles sent in the last gfx_run */
unsigned gfx_error_count(void); /* bad addresses, out-of-range indices, unknown ops */
void gfx_counts_take(unsigned out[3]); /* shaded vertices, loaded vertices, combiner compiles */
void gfx_prof_take(unsigned out[7]); /* vtx, tri, tex, mtx, whole list, shade, ge; cycles */
void gfx_tex_fail_detail(unsigned *decode, unsigned *pack, unsigned *vram);
/* the frame being built is captured; rects textured from [dst, dst + bytes) show the capture afterwards */
void gfx_capture_request(const void *dst, unsigned bytes);
/* frame skip: 1 while the next frame must be drawn (a display capture requested or in progress) */
int gfx_skip_blocked(void);
void gfx_tex_stats(unsigned *hits, unsigned *misses, unsigned *fails); /* totals since gfx_init */
/* palettes loaded from [start, start + size) may change in place (the per-frame graphics pool) */
void gfx_nds_set_volatile_range(const void *start, unsigned size);

#endif
