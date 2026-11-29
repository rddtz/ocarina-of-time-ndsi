/* Texture cache: N64 texture key -> region of texture VRAM.
 * VRAM is a ring; making room evicts what overlaps, except textures already
 * used this frame (their polygons are still to be rendered). */
#include <string.h>
#include "tex_cache.h"
#include "tex_pack.h"
#include "n64_gbi.h"

void tex_cache_init(TexCache *c, const GeBackend *be) {
    memset(c, 0, sizeof(*c));
    c->be = be;
    c->frame = 1;
}

void tex_cache_begin_frame(TexCache *c) {
    c->frame++;
    c->stage_used = 0;
}

static uint32_t tlut_hash(const TexDesc *d) {
    if (d->fmt != G_IM_FMT_CI || !d->tlut) return 0;
    int n = d->siz == G_IM_SIZ_4b ? 16 : 256;
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ d->tlut[i]) * 16777619u;
    return h | 1;
}

static void make_key(const TexDesc *d, TexKey *k) {
    memset(k, 0, sizeof(*k));
    k->addr = d->addr;
    k->tlut_hash = tlut_hash(d);
    k->w = d->width, k->h = d->height, k->line = d->line_bytes;
    k->fmt = d->fmt, k->siz = d->siz;
    k->cms = d->cms, k->cmt = d->cmt, k->masks = d->masks, k->maskt = d->maskt;
}

static int same_key(const TexKey *a, const TexKey *b) {
    return a->addr == b->addr && a->tlut_hash == b->tlut_hash && a->w == b->w && a->h == b->h &&
           a->line == b->line && a->fmt == b->fmt && a->siz == b->siz && a->cms == b->cms && a->cmt == b->cmt &&
           a->masks == b->masks && a->maskt == b->maskt;
}

/* Reserve [off, off + bytes) in VRAM. -1 if a texture used this frame is in the way. */
static int64_t vram_alloc(TexCache *c, uint32_t bytes) {
    if (bytes > TEX_VRAM_BYTES) return -1;
    uint32_t off = c->ring;
    if (off + bytes > TEX_VRAM_BYTES) off = 0;
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++) {
        TexEntry *e = &c->e[i];
        if (e->used && e->tex.vram_off < off + bytes && off < e->tex.vram_off + e->bytes &&
            e->last_frame == c->frame)
            return -1;
    }
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++) {
        TexEntry *e = &c->e[i];
        if (e->used && e->tex.vram_off < off + bytes && off < e->tex.vram_off + e->bytes) e->used = 0;
    }
    c->ring = (off + bytes + 7) & ~7u;
    return off;
}

static TexEntry *free_entry(TexCache *c) {
    TexEntry *old = 0;
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++) {
        TexEntry *e = &c->e[i];
        if (!e->used) return e;
        if (e->last_frame != c->frame && (!old || e->last_frame < old->last_frame)) old = e;
    }
    return old; /* its VRAM is simply abandoned to the ring */
}

const GeTex *tex_cache_get(TexCache *c, const TexDesc *d) {
    TexKey k;
    make_key(d, &k);
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++) {
        TexEntry *e = &c->e[i];
        if (e->used && same_key(&e->key, &k)) {
            e->last_frame = c->frame;
            c->stats.hits++;
            return &e->tex;
        }
    }
    c->stats.misses++;

    TexPacked p;
    int fmt = tex_format_for(d->fmt);
    uint8_t *dst = c->stage + c->stage_used;
    if (tex_decode_rgba8888(d, c->rgba, TEX_DECODE_MAX_TEXELS) ||
        tex_pack(c->rgba, d->width, d->height, fmt, dst, TEX_STAGE_BYTES - c->stage_used, &p)) {
        c->stats.fails++;
        return 0;
    }
    TexEntry *e = free_entry(c);
    int64_t off = e ? vram_alloc(c, p.bytes) : -1;
    if (off < 0) {
        c->stats.fails++;
        return 0;
    }
    c->stage_used = (c->stage_used + p.bytes + 3) & ~3u;

    e->key = k;
    e->bytes = p.bytes;
    e->last_frame = c->frame;
    e->used = 1;
    e->tex.vram_off = (uint32_t)off;
    e->tex.format = p.format;
    e->tex.log_w = p.log_w;
    e->tex.log_h = p.log_h;
    e->tex.repeat_s = !(d->cms & G_TX_CLAMP) && d->masks;
    e->tex.repeat_t = !(d->cmt & G_TX_CLAMP) && d->maskt;
    e->tex.mirror_s = (d->cms & G_TX_MIRROR) && d->masks;
    e->tex.mirror_t = (d->cmt & G_TX_MIRROR) && d->maskt;
    c->be->tex_upload(c->be->ctx, e->tex.vram_off, dst, p.bytes);
    c->stats.uploads++;
    return &e->tex;
}
