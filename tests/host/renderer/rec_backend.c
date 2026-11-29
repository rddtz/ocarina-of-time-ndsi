#include <string.h>
#include "rec_backend.h"

static void tri(void *c, const GeVtx *a, const GeVtx *b, const GeVtx *d) {
    Rec *r = c;
    if (r->tris < REC_TRIS) {
        r->tri[r->tris][0] = *a;
        r->tri[r->tris][1] = *b;
        r->tri[r->tris][2] = *d;
    }
    r->tris++;
}
static void proj(void *c, const int32_t m[16]) {
    Rec *r = c;
    memcpy(r->proj, m, sizeof(r->proj));
    r->proj_loads++;
}
static void model(void *c, const int32_t m[16]) {
    Rec *r = c;
    memcpy(r->model, m, sizeof(r->model));
    r->model_loads++;
}
static void poly(void *c, int mode, int alpha31) {
    Rec *r = c;
    r->cull = mode;
    r->alpha = alpha31;
    r->cull_calls++;
}
static void vp(void *c, int x, int y, int w, int h) {
    Rec *r = c;
    r->vp[0] = x, r->vp[1] = y, r->vp[2] = w, r->vp[3] = h;
    r->vp_calls++;
}
static void upload(void *c, uint32_t off, const void *data, uint32_t bytes) {
    Rec *r = c;
    (void)data;
    r->uploads++;
    r->last_upload_off = off;
    r->last_upload_bytes = bytes;
}
static void bind(void *c, const GeTex *t) {
    Rec *r = c;
    r->bound = t;
    r->binds++;
}
static void rect(void *c, const GeRect *g) {
    Rec *r = c;
    r->last_rect = *g;
    r->rects++;
}
static void nop(void *c) { (void)c; }

void rec_init(Rec *r, GeBackend *be) {
    memset(r, 0, sizeof(*r));
    memset(be, 0, sizeof(*be));
    be->ctx = r;
    be->begin_frame = nop;
    be->end_frame = nop;
    be->set_viewport = vp;
    be->load_projection = proj;
    be->load_modelview = model;
    be->set_poly = poly;
    be->triangle = tri;
    be->tex_upload = upload;
    be->bind_texture = bind;
    be->rect = rect;
}
