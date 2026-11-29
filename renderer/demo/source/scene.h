#ifndef SCENE_H
#define SCENE_H

union Gfx;

/* Builds this frame's display list: a lit cube spun by angle (radians). */
union Gfx *scene_build(float angle);

#endif
