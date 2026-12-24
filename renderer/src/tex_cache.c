/* Texture cache: N64 texture key -> region of texture VRAM.
 * VRAM is a ring; making room evicts what overlaps, except textures already
 * used this frame (their polygons are still to be rendered). */
#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include "tex_cache.h"
#include "tex_pack.h"
#include "tex_quant.h"
#include "n64_gbi.h"

void tex_cache_init(TexCache *c, const GeBackend *be) {
    memset(c, 0, sizeof(*c));
    c->be = be;
    c->frame = 1;
    c->pal_ring = TEX_PAL_FIRST;
    c->vram_bytes = TEX_VRAM_BYTES;
    memset(c->slot, 0xFF, sizeof(c->slot));
}

/* A texture of the last frame found no room (short_bytes, the smallest one) though the gaps between the others add up
 * to it: pack them, a run per frame. The textures after the first gap are dropped and load again next to each other,
 * which moves the gap up to the next ones, until the missing texture fits or no gap is left. */
static void vram_defrag(TexCache *c) {
    static uint16_t live[TEX_CACHE_ENTRIES];
    int n = 0, i;
    uint32_t used = 0, end = 0, drop = 0;
    for (i = 0; i < TEX_CACHE_ENTRIES; i++) {
        if (!c->e[i].used || c->e[i].last_frame != c->frame) continue;
        int j = n++;
        for (; j > 0 && c->e[live[j - 1]].tex.vram_off > c->e[i].tex.vram_off; j--) live[j] = live[j - 1];
        live[j] = (uint16_t)i;
    }
    for (i = 0; i < n; i++) /* entries sharing their texels count once */
        if (!i || c->e[live[i]].tex.vram_off != c->e[live[i - 1]].tex.vram_off) used += (c->e[live[i]].bytes + 7) & ~7u;
    if (used + c->short_bytes > c->vram_bytes) return; /* full */
    for (i = 0; i < n && c->e[live[i]].tex.vram_off <= end; i++) end = (c->e[live[i]].tex.vram_off + c->e[live[i]].bytes + 7) & ~7u;
    c->ring = end;
    for (; i < n; i++) {
        TexEntry *e = &c->e[live[i]];
        if (i && !c->e[live[i - 1]].used && c->e[live[i - 1]].tex.vram_off == e->tex.vram_off) {
            e->used = 0; /* shares the texels just dropped */
            continue;
        }
        if (e->tex.vram_off - end - drop >= c->short_bytes || drop + e->bytes > TEX_STAGE_BYTES / 2) break;
        drop += (e->bytes + 7) & ~7u;
        e->used = 0;
    }
}

uint32_t tex_cache_ws_peak; /* debug: largest texture VRAM working set of one frame (bytes) */
void tex_cache_begin_frame(TexCache *c) {
    uint32_t ws = 0;
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++)
        if (c->e[i].used && c->e[i].last_frame == c->frame) ws += c->e[i].bytes;
    if (ws > tex_cache_ws_peak) tex_cache_ws_peak = ws;
    if (c->short_bytes) vram_defrag(c);
    c->short_bytes = 0;
    c->frame++;
    c->stage_used = 0;
}

void tex_cache_set_limit(TexCache *c, uint32_t bytes) {
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++) {
        TexEntry *e = &c->e[i];
        if (e->used && e->tex.vram_off + e->bytes > bytes) e->used = 0;
    }
    c->vram_bytes = bytes;
    if (c->ring >= bytes) c->ring = 0;
}

static uint32_t tlut_hash(TexCache *c, const TexDesc *d) {
    if (d->fmt != G_IM_FMT_CI || !d->tlut) return 0;
    if (d->tlut_hash) return d->tlut_hash | 1; /* known from its LOADTLUT (rdp_tex.c) */
    uint32_t n = d->siz == G_IM_SIZ_4b ? 16 : 256;
    /* hashing 256 entries per lookup is costly: remember it per palette slice until the next LOADTLUT */
    unsigned m = ((uintptr_t)d->tlut >> 5) & 15;
    if (d->tlut_gen && c->tlut_memo[m].tlut == d->tlut && c->tlut_memo[m].n == n && c->tlut_memo[m].gen == d->tlut_gen)
        return c->tlut_memo[m].hash;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ d->tlut[i]) * 16777619u;
    h |= 1;
    c->tlut_memo[m].tlut = d->tlut, c->tlut_memo[m].n = n, c->tlut_memo[m].gen = d->tlut_gen;
    c->tlut_memo[m].hash = h;
    return h;
}

static void make_key(TexCache *c, const TexDesc *d, TexKey *k) {
    memset(k, 0, sizeof(*k));
    k->addr = d->addr;
    k->tlut_hash = tlut_hash(c, d);
    k->w = d->width, k->h = d->height, k->line = d->line_bytes;
    k->fmt = d->fmt, k->siz = d->siz;
    k->cms = d->cms, k->cmt = d->cmt, k->masks = d->masks, k->maskt = d->maskt;
    k->opaque = d->opaque, k->alpha_cut = d->alpha_cut, k->alpha_only = d->alpha_only;
}

static uint32_t key_hash(const TexKey *k) {
    uint32_t h = (uint32_t)(uintptr_t)k->addr * 2654435761u;
    h ^= k->tlut_hash + 0x9E3779B9u + (h << 6) + (h >> 2);
    h ^= ((uint32_t)k->w << 16 | k->h) + ((uint32_t)k->fmt << 8 | k->siz) * 31u;
    return h ^ (h >> 15);
}

static void slot_insert(TexCache *c, uint32_t h, int idx) {
    for (uint32_t i = h & (TEX_HASH_SLOTS - 1);; i = (i + 1) & (TEX_HASH_SLOTS - 1)) {
        if (c->slot[i] < 0) {
            c->slot[i] = (int16_t)idx;
            return;
        }
    }
}

/* drop the stale slots of reused entries: rebuild from the live entries */
static void slot_rebuild(TexCache *c) {
    memset(c->slot, 0xFF, sizeof(c->slot));
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++)
        if (c->e[i].used) slot_insert(c, key_hash(&c->e[i].key), i);
    c->inserts = 0;
}

static int same_key(const TexKey *a, const TexKey *b) {
    return a->addr == b->addr && a->tlut_hash == b->tlut_hash && a->w == b->w && a->h == b->h &&
           a->line == b->line && a->fmt == b->fmt && a->siz == b->siz && a->cms == b->cms && a->cmt == b->cmt &&
           a->masks == b->masks && a->maskt == b->maskt && a->opaque == b->opaque &&
           a->alpha_cut == b->alpha_cut && a->alpha_only == b->alpha_only;
}

/* an entry was filled: its row in the search tables */
static void entry_placed(TexCache *c, const TexEntry *e) {
    int i = (int)(e - c->e);
    c->vram_iv[i] = (e->tex.vram_off >> 3) << 16 | ((e->tex.vram_off + e->bytes - 1) >> 3);
    c->pal_iv[i] = e->pal_bytes ? (e->tex.pal_off >> 4) << 16 | ((e->tex.pal_off + e->pal_bytes - 1) >> 4) : 0xFFFF0000u;
    c->pal_hash[i] = e->pal_hash;
}

/* the first row from i on that overlaps the units lo..hi; TEX_CACHE_ENTRIES: none */
TEX_HOT static int iv_next(const uint32_t *iv, int i, uint32_t lo, uint32_t hi) {
    for (; i < TEX_CACHE_ENTRIES; i++)
        if ((iv[i] & 0xFFFF) >= lo && iv[i] >> 16 <= hi) break;
    return i;
}

/* Reserve [off, off + bytes) in VRAM, ring order. A texture used this frame in the way makes the search jump
 * past it; -1 when a whole lap finds no room. What overlaps the reserved range is evicted. */
static int64_t vram_alloc_keep(TexCache *c, uint32_t bytes, uint32_t keep_from) {
    if (bytes > c->vram_bytes) return -1;
    uint32_t off = c->ring, travelled = 0;
    for (;;) {
        if (off + bytes > c->vram_bytes) {
            travelled += c->vram_bytes - off;
            off = 0;
        }
        if (travelled > c->vram_bytes) return -1;
        const TexEntry *block = 0;
        for (int i = -1; !block && (i = iv_next(c->vram_iv, i + 1, off >> 3, (off + bytes - 1) >> 3)) < TEX_CACHE_ENTRIES;)
            if (c->e[i].used && c->e[i].last_frame >= keep_from) block = &c->e[i];
        if (!block) break;
        uint32_t next = (block->tex.vram_off + block->bytes + 7) & ~7u;
        travelled += next - off;
        off = next;
    }
    for (int i = -1; (i = iv_next(c->vram_iv, i + 1, off >> 3, (off + bytes - 1) >> 3)) < TEX_CACHE_ENTRIES;) c->e[i].used = 0;
    c->ring = (off + bytes + 7) & ~7u;
    return off;
}

/* Skip textures used this frame or the last one (the working set: evicting them only makes them miss again
 * later this frame); with no room left that way, skip only this frame's. */
static int64_t vram_alloc(TexCache *c, uint32_t bytes) {
    int64_t off = vram_alloc_keep(c, bytes, c->frame - 1);
    return off >= 0 ? off : vram_alloc_keep(c, bytes, c->frame);
}

static TexEntry *free_entry(TexCache *c) {
    TexEntry *old = 0;
    for (int n = 0; n < TEX_CACHE_ENTRIES; n++) {
        uint32_t i = (c->free_at + (uint32_t)n) % TEX_CACHE_ENTRIES;
        TexEntry *e = &c->e[i];
        if (!e->used) {
            c->free_at = i;
            return e;
        }
        if (e->last_frame != c->frame && (!old || e->last_frame < old->last_frame)) old = e; /* least recent */
    }
    return old; /* its VRAM is simply abandoned to the ring */
}

/* Reserve [off, off + bytes) of palette VRAM like vram_alloc; textures owning a palette there are dropped. */
static int64_t pal_alloc_keep(TexCache *c, uint32_t bytes, uint32_t keep_from) {
    const uint32_t span = TEX_PAL_BYTES - TEX_PAL_FIRST;
    uint32_t off = (c->pal_ring + 15) & ~15u, travelled = 0;
    for (;;) {
        if (off + bytes > TEX_PAL_BYTES) {
            travelled += TEX_PAL_BYTES - off;
            off = TEX_PAL_FIRST;
        }
        if (travelled > span) return -1;
        const TexEntry *block = 0;
        for (int i = -1; !block && (i = iv_next(c->pal_iv, i + 1, off >> 4, (off + bytes - 1) >> 4)) < TEX_CACHE_ENTRIES;)
            if (c->e[i].used && c->e[i].last_frame >= keep_from) block = &c->e[i];
        if (!block) break;
        uint32_t next = (block->tex.pal_off + block->pal_bytes + 15) & ~15u;
        travelled += next - off;
        off = next;
    }
    for (int i = -1; (i = iv_next(c->pal_iv, i + 1, off >> 4, (off + bytes - 1) >> 4)) < TEX_CACHE_ENTRIES;) c->e[i].used = 0;
    c->pal_ring = off + bytes;
    return off;
}

/* Palettes are shared: many CI textures of a scene use the same TLUT, and one VRAM copy per texture
 * filled the 64 KB of palette VRAM (missing textures in the intro cutscenes). */
static uint32_t pal_content_hash(const uint16_t *pal, uint32_t bytes) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < bytes / 2; i++) h = (h ^ pal[i]) * 16777619u;
    return h | 1;
}

/* a live texture whose palette has this content (its VRAM copy can be reused, no upload) */
TEX_HOT static const TexEntry *pal_find(const TexCache *c, uint32_t hash, uint32_t bytes) {
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++) {
        const TexEntry *e = &c->e[i];
        if (c->pal_hash[i] == hash && e->used && e->pal_bytes == bytes) return e;
    }
    return 0;
}

static int64_t pal_alloc(TexCache *c, uint32_t bytes) {
    int64_t off = pal_alloc_keep(c, bytes, c->frame - 1);
    return off >= 0 ? off : pal_alloc_keep(c, bytes, c->frame);
}

/* A CI texture can use a DS palette format when no entry but index 0 is transparent. */
static int palette_usable(const TexDesc *d, int *color0_transparent) {
    int n = d->siz == G_IM_SIZ_4b ? 16 : 256;
    *color0_transparent = !(d->tlut[0] & 1);
    for (int i = 1; i < n; i++)
        if (!(d->tlut[i] & 1)) return 0;
    return 1;
}

static uint8_t *stage_take(TexCache *c, uint32_t bytes) {
    if (c->stage_used + bytes > TEX_STAGE_BYTES) return 0;
    uint8_t *p = c->stage + c->stage_used;
    c->stage_used = (c->stage_used + bytes + 3) & ~3u;
    return p;
}

/* debug: log the next N misses (DSi game build provides dsi_print) */
extern void dsi_print(const char *s) __attribute__((weak));
int tex_cache_log_misses;
static void log_miss(const TexDesc *d, const char *what, uint32_t stage) {
    if (tex_cache_log_misses <= 0 || !dsi_print) return;
    tex_cache_log_misses--;
    char b[64];
    snprintf(b, sizeof b, "%s %08x %dx%d f%d s%d st%u\n", what, (unsigned)(uintptr_t)d->addr, d->width, d->height,
             d->fmt, d->siz, (unsigned)(stage >> 10));
    dsi_print(b);
}

/* geo_cache.c records which entries a block uses */
static void log_use(TexCache *c, TexEntry *e) {
    if (!c->log) return;
    for (uint32_t i = 0; i < c->log_n; i++)
        if (c->log[i] == e) return;
    if (c->log_n < c->log_max) c->log[c->log_n++] = e;
    else c->degraded++; /* too many to check: the block is not kept */
}

static TexEntry *lookup(TexCache *c, const TexKey *k, uint32_t h) {
    for (uint32_t i = h & (TEX_HASH_SLOTS - 1); c->slot[i] >= 0; i = (i + 1) & (TEX_HASH_SLOTS - 1)) {
        TexEntry *e = &c->e[c->slot[i]];
        if (e->used && same_key(&e->key, k)) {
            e->last_frame = c->frame;
            c->stats.hits++;
            log_use(c, e);
            return e;
        }
    }
    return 0;
}

const GeTex *tex_cache_get(TexCache *c, const TexDesc *d) {
    TexKey k;
    make_key(c, d, &k);
    uint32_t h = key_hash(&k);
    TexEntry *hit = lookup(c, &k, h);
    if (hit) return &hit->tex;
    c->stats.misses++;
    log_miss(d, "miss", c->stage_used);
    tex_cache_room(c);

    TexPacked p;
    int c0 = 0;
    int paletted = d->fmt == G_IM_FMT_CI && d->tlut && (d->siz == G_IM_SIZ_4b || d->siz == G_IM_SIZ_8b) &&
                   (d->opaque || palette_usable(d, &c0));
    if (d->opaque) c0 = 0;
    uint32_t stage_mark = c->stage_used;
    uint8_t *dst = c->stage + c->stage_used;
    uint16_t *pal = 0;
    uint32_t pal_bytes = 0;
    if (paletted) {
        int fmt = d->siz == G_IM_SIZ_4b ? GE_TEX_PAL16 : GE_TEX_PAL256;
        if (tex_decode_ci_indices(d, c->rgba, TEX_DECODE_MAX_TEXELS * 4)) {
            c->degraded++, c->stats.fails++, c->stats.fail_decode++;
            log_miss(d, "FAIL dec", c->stage_used);
            return 0;
        }
        if (tex_pack_indices(c->rgba, d->width, d->height, fmt, dst, TEX_STAGE_BYTES - c->stage_used, &p)) {
            c->degraded++, c->stats.fails++, c->stats.fail_pack++;
            log_miss(d, "FAIL pack", c->stage_used);
            return 0;
        }
        c->stage_used = (c->stage_used + p.bytes + 3) & ~3u;
        pal_bytes = (d->siz == G_IM_SIZ_4b ? 16u : 256u) * 2u;
        pal = (uint16_t *)stage_take(c, pal_bytes);
        if (!pal) {
            c->stage_used = stage_mark;
            c->degraded++, c->stats.fails++, c->stats.fail_pack++;
            log_miss(d, "FAIL pack", c->stage_used);
            return 0;
        }
        for (uint32_t i = 0; i < pal_bytes / 2; i++) { /* N64 RGBA5551 -> DS BGR555 */
            uint16_t n = d->tlut[i];
            pal[i] = (uint16_t)(((n >> 11) & 31) | (((n >> 6) & 31) << 5) | (((n >> 1) & 31) << 10));
        }
    } else {
        /* direct color (RGBA, I, IA): the format by tex_choose_format */
        uint32_t n = (uint32_t)d->width * d->height;
        static uint8_t idx[TEX_DECODE_MAX_TEXELS];
        static uint16_t qpal[256];
        uint16_t *px = (uint16_t *)(void *)c->rgba;
        int ncol = 0, c0t = 0, clear, gray, fmt;
        int rgb = !d->alpha_only && !tex_decode_rgb5a1(d, px, TEX_DECODE_MAX_TEXELS, &clear, &gray);
        if (!rgb && tex_decode_rgba8888(d, c->rgba, TEX_DECODE_MAX_TEXELS)) {
            c->degraded++, c->stats.fails++, c->stats.fail_decode++;
            log_miss(d, "FAIL dec", c->stage_used);
            return 0;
        }
        fmt = rgb ? tex_choose_rgb5a1(px, (int)n, clear, gray, idx, qpal, &ncol, &c0t)
                  : tex_choose_format(d, c->rgba, (int)n, idx, qpal, &ncol, &c0t);
        if (fmt < 0) {
            c->degraded++, c->stats.fails++, c->stats.fail_pack++;
            log_miss(d, "FAIL pack", c->stage_used);
            return 0;
        }
        int r = ncol ? tex_pack_indices(idx, d->width, d->height, fmt, dst, TEX_STAGE_BYTES - c->stage_used, &p)
                : rgb ? tex_pack_rgb5a1(px, d->width, d->height, dst, TEX_STAGE_BYTES - c->stage_used, &p)
                : tex_pack(c->rgba, d->width, d->height, fmt, dst, TEX_STAGE_BYTES - c->stage_used, &p);
        if (r) {
            c->degraded++, c->stats.fails++, c->stats.fail_pack++;
            log_miss(d, "FAIL pack", c->stage_used);
            return 0;
        }
        c->stage_used = (c->stage_used + p.bytes + 3) & ~3u;
        if (ncol) {
            pal_bytes = (uint32_t)ncol * 2u;
            pal = (uint16_t *)stage_take(c, pal_bytes);
            if (!pal) {
                c->stage_used = stage_mark;
                c->degraded++, c->stats.fails++, c->stats.fail_pack++;
                return 0;
            }
            memcpy(pal, qpal, pal_bytes);
            c0 = c0t;
        }
    }

    TexEntry *e = free_entry(c);
    int64_t off = e ? vram_alloc(c, p.bytes) : -1;
    int64_t poff = 0;
    uint32_t phash = pal ? pal_content_hash(pal, pal_bytes) : 0;
    const TexEntry *share = (off >= 0 && pal) ? pal_find(c, phash, pal_bytes) : 0;
    if (share) poff = share->tex.pal_off;
    else if (off >= 0 && pal) poff = pal_alloc(c, pal_bytes);
    if (off < 0 || poff < 0) {
        c->stage_used = stage_mark;
        c->degraded++, c->stats.fails++, c->stats.fail_vram++;
        if (!e) c->stats.fail_entry++;
        else if (off >= 0) c->stats.fail_pal++;
        else if (!c->short_bytes || p.bytes < c->short_bytes) c->short_bytes = p.bytes;
        log_miss(d, "FAIL vram", c->stage_used);
        return 0;
    }

    e->key = k;
    e->gen = ++c->gen;
    log_use(c, e);
    e->bytes = p.bytes;
    e->pal_bytes = pal ? pal_bytes : 0;
    e->pal_hash = phash;
    e->img_id = 0;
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
    e->tex.color0_transparent = pal ? (uint8_t)c0 : 0;
    e->tex.pal_off = pal ? (uint32_t)poff : 0;
    entry_placed(c, e);
    if (++c->inserts > TEX_HASH_SLOTS / 2 - TEX_CACHE_ENTRIES) slot_rebuild(c);
    else slot_insert(c, h, (int)(e - c->e));
    c->be->tex_upload(c->be->ctx, e->tex.vram_off, dst, p.bytes);
    if (pal && !share && c->be->pal_upload) c->be->pal_upload(c->be->ctx, e->tex.pal_off, pal, pal_bytes);
    c->stats.uploads++;
    return &e->tex;
}

const GeTex *tex_cache_find(TexCache *c, const TexKey *k) {
    TexEntry *e = lookup(c, k, key_hash(k));
    return e ? &e->tex : 0;
}

void tex_cache_room(TexCache *c) {
    if (TEX_STAGE_BYTES - c->stage_used >= TEX_STAGE_ROOM || !c->be->upload_flush) return;
    c->be->upload_flush(c->be->ctx);
    c->stage_used = 0;
}

uint8_t *tex_cache_stage(TexCache *c, uint32_t bytes) {
    return stage_take(c, bytes);
}

const GeTex *tex_cache_put(TexCache *c, const TexKey *k, const uint8_t *data, const TexPacked *p, const uint16_t *pal,
                           uint32_t pal_bytes, const GeTex *prev) {
    /* a texture rebuilt every frame takes over its previous version's VRAM: no churn through the ring */
    TexEntry *e = 0;
    if (prev && prev >= &c->e[0].tex && prev <= &c->e[TEX_CACHE_ENTRIES - 1].tex) {
        TexEntry *o = &c->e[((const uint8_t *)prev - (const uint8_t *)&c->e[0].tex) / sizeof(TexEntry)];
        if (&o->tex == prev && o->used && !o->img_id && o->last_frame != c->frame && o->key.addr == k->addr &&
            o->key.fmt == k->fmt && o->bytes == p->bytes && o->pal_bytes == (pal ? pal_bytes : 0))
            e = o;
    }
    if (!e) {
        e = free_entry(c);
        int64_t off = e ? vram_alloc(c, p->bytes) : -1;
        int64_t poff = 0;
        if (off >= 0 && pal) poff = pal_alloc(c, pal_bytes);
        if (off < 0 || poff < 0) {
            c->degraded++, c->stats.fails++, c->stats.fail_vram++;
            if (!e) c->stats.fail_entry++;
            else if (off >= 0) c->stats.fail_pal++;
            else if (!c->short_bytes || p->bytes < c->short_bytes) c->short_bytes = p->bytes;
            return 0;
        }
        e->tex.vram_off = (uint32_t)off;
        e->tex.pal_off = pal ? (uint32_t)poff : 0;
    }
    e->key = *k;
    e->gen = ++c->gen;
    log_use(c, e);
    e->bytes = p->bytes;
    e->pal_bytes = pal ? pal_bytes : 0;
    /* never shared: its palette changes with every rebuild. A hash left by the entry's previous texture made
     * that texture, loaded again, reuse this palette (tex_cache_get, pal_find): wrong colors and alpha */
    e->pal_hash = 0;
    e->img_id = 0;
    e->last_frame = c->frame;
    e->used = 1;
    e->tex.format = p->format;
    e->tex.log_w = p->log_w;
    e->tex.log_h = p->log_h;
    e->tex.repeat_s = e->tex.repeat_t = e->tex.mirror_s = e->tex.mirror_t = 0;
    e->tex.color0_transparent = 0;
    entry_placed(c, e);
    if (++c->inserts > TEX_HASH_SLOTS / 2 - TEX_CACHE_ENTRIES) slot_rebuild(c);
    else slot_insert(c, key_hash(k), (int)(e - c->e));
    c->be->tex_upload(c->be->ctx, e->tex.vram_off, data, p->bytes);
    if (pal && c->be->pal_upload) c->be->pal_upload(c->be->ctx, e->tex.pal_off, pal, pal_bytes);
    c->stats.uploads++;
    return &e->tex;
}

static const TexEntry *image_find(const TexCache *c, const uint8_t *addr, uint32_t img_id) {
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++)
        if (c->e[i].img_id == img_id && c->e[i].used && c->e[i].key.addr == addr) return &c->e[i];
    return 0;
}

void tex_cache_set_image(const GeTex *t, uint32_t img_id) {
    ((TexEntry *)(uintptr_t)((const uint8_t *)t - offsetof(TexEntry, tex)))->img_id = img_id;
}

int tex_cache_has_image(const TexCache *c, const uint8_t *addr, uint32_t img_id) {
    return image_find(c, addr, img_id) != 0;
}

const GeTex *tex_cache_put_pal(TexCache *c, const TexKey *k, uint32_t img_id, const uint16_t *pal, uint32_t pal_bytes,
                               const GeTex *prev) {
    const TexEntry *img = image_find(c, k->addr, img_id);
    if (!img) return 0;
    TexEntry n = *img; /* a copy: the room for the palette may cost that entry its own, the texels stay */
    TexEntry *e = 0;
    if (prev) {
        TexEntry *o = (TexEntry *)(uintptr_t)((const uint8_t *)prev - offsetof(TexEntry, tex));
        if (o->used && o->img_id == img_id && o->last_frame != c->frame && o->key.addr == k->addr && o->pal_bytes == pal_bytes)
            e = o, n = *o;
    }
    if (!e) {
        e = free_entry(c);
        int64_t poff = e ? pal_alloc(c, pal_bytes) : -1;
        if (poff < 0) return 0;
        n.tex.pal_off = (uint32_t)poff;
    }
    n.key = *k, n.gen = ++c->gen, n.pal_bytes = pal_bytes, n.pal_hash = 0, n.last_frame = c->frame, n.used = 1;
    *e = n;
    entry_placed(c, e);
    log_use(c, e);
    if (++c->inserts > TEX_HASH_SLOTS / 2 - TEX_CACHE_ENTRIES) slot_rebuild(c);
    else slot_insert(c, key_hash(k), (int)(e - c->e));
    if (c->be->pal_upload) c->be->pal_upload(c->be->ctx, e->tex.pal_off, pal, pal_bytes);
    c->stats.uploads++;
    return &e->tex;
}

void tex_cache_invalidate_range(TexCache *c, const void *start, uint32_t size) {
    const uint8_t *lo = (const uint8_t *)start, *hi = lo + size;
    for (int i = 0; i < TEX_CACHE_ENTRIES; i++) {
        TexEntry *e = &c->e[i];
        /* a texture whose source starts in the range (glyph slots, do-action labels, rewritten buffers): no
         * lookup may find it again; its VRAM stays reserved like any entry until the ring reclaims it, so
         * polygons of the frame being built that use it keep their texels */
        if (e->used && e->key.addr >= lo && e->key.addr < hi) e->key.addr = (const uint8_t *)1, e->key.tlut_hash = 0, e->gen = ++c->gen;
    }
}
