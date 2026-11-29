#ifndef SCENE_H
#define SCENE_H

#include <stdint.h>

union Gfx;

/* Builds this frame's display list: a lit cube spun by angle (radians). */
union Gfx *scene_build(float angle);

/* Debug: float reference clip coords (20.12 raw) of cube vertex i. */
void scene_expect(float angle, int i, int16_t pos[3], int32_t clip[4]);

#endif
