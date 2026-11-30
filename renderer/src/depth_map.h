#ifndef DEPTH_MAP_H
#define DEPTH_MAP_H

/* The game's depth range is squeezed into DS ndc z in [-1, 0.97]: ndc_ds = (A * ndc - B) / 4096.
 * The N64 sky is drawn without the z-buffer and never hides anything; on the DS it is drawn at a depth
 * (draw-order layers, rsp_decode.c next_layer), so the band (0.97, 1] is kept for it: scenery far away
 * (ndc near 1) stays in front of the sky. */
#define DEPTH_A 4034
#define DEPTH_B 62

#endif
