#ifndef REC_BACKEND_H
#define REC_BACKEND_H

#include "ge_backend.h"

#define REC_TRIS 64

typedef struct {
    int tris;
    GeVtx tri[REC_TRIS][3];
    int proj_loads, model_loads;
    int32_t proj[16], model[16];
    int cull, cull_calls, alpha;
    int vp[4], vp_calls;
    int uploads, binds;
    uint32_t last_upload_off, last_upload_bytes;
    const GeTex *bound;
    GeRect last_rect;
    int rects;
} Rec;

void rec_init(Rec *r, GeBackend *be);

#endif
