#ifndef TEX_CACHE_H
#define TEX_CACHE_H

#include <stdint.h>
#include "ge_backend.h"
#include "tex_decode.h"
#include "tex_pack.h"

#define TEX_VRAM_BYTES (256u * 1024u)  /* default: VRAM banks A+B; vram_bytes may be raised to 512K (A-D) */
#define TEX_CACHE_ENTRIES 512
#define TEX_HASH_SLOTS 2048 /* power of two, > 2x entries */
#define TEX_STAGE_BYTES (128u * 1024u) /* packed data waiting for the VBlank copy */
#define TEX_PAL_BYTES (64u * 1024u)    /* palette VRAM (bank E) */
#define TEX_PAL_FIRST 64u              /* 0..63: the fixed A5I3 gray palette */

typedef struct {
    const uint8_t *addr;
    uint32_t tlut_hash;
    uint16_t w, h, line;
    uint8_t fmt, siz, cms, cmt, masks, maskt;
    uint8_t opaque, alpha_cut, alpha_only;
} TexKey;

typedef struct {
    TexKey key;
    GeTex tex;
    uint32_t bytes;
    uint32_t pal_bytes; /* 0: no palette of its own */
    uint32_t pal_hash; /* palette content hash: identical palettes share one VRAM slot */
    uint32_t img_id; /* not 0: its texels may be shared by entries with other palettes (tex_cache_put_pal) */
    uint32_t last_frame;
    uint32_t gen; /* changes whenever the entry is filled or invalidated (geo_cache.c checks its blocks' textures) */
    uint8_t used;
} TexEntry;

typedef struct {
    uint32_t hits, misses, uploads, fails;
    uint32_t fail_decode, fail_pack, fail_vram; /* breakdown of fails */
    uint32_t fail_entry, fail_pal;              /* of fail_vram: no cache entry free / no palette room */
} TexCacheStats;

typedef struct TexCache {
    const GeBackend *be;
    TexEntry e[TEX_CACHE_ENTRIES];
    /* the entries' places side by side, for the searches of a miss: first unit << 16 | last unit, of 8 bytes (vram)
     * and 16 bytes (palette). Set when an entry is filled, stale once it is not used */
    uint32_t vram_iv[TEX_CACHE_ENTRIES], pal_iv[TEX_CACHE_ENTRIES], pal_hash[TEX_CACHE_ENTRIES];
    uint32_t free_at;             /* the search for an unused entry starts here */
    int16_t slot[TEX_HASH_SLOTS]; /* key hash -> entry index, -1 empty; may point at reused entries */
    uint32_t inserts;             /* since the last rebuild of slot[] */
    uint32_t ring;       /* next VRAM offset */
    uint32_t pal_ring;   /* next palette VRAM offset */
    uint32_t vram_bytes; /* texture VRAM size in use */
    uint32_t short_bytes; /* the smallest texture of this frame that found no room in it, 0: none */
    uint32_t frame;
    uint32_t stage_used;
    TexCacheStats stats;
    uint32_t gen;      /* last TexEntry gen given */
    TexEntry **log;    /* geo_cache.c recording: every entry used is appended here */
    uint32_t log_n, log_max;
    uint32_t degraded; /* events that drew a frame other than the cache-warm way (fails, bake budget) */
    struct {
        const uint16_t *tlut;
        uint32_t n, gen, hash;
    } tlut_memo[16]; /* palette hash by palette slice, valid while the RDP tlut_gen holds */
    uint8_t stage[TEX_STAGE_BYTES];
    uint8_t rgba[TEX_DECODE_MAX_TEXELS * 4];
} TexCache;

void tex_cache_init(TexCache *c, const GeBackend *be);
/* frame++ and staging reset; call after the backend copied this frame's uploads */
void tex_cache_begin_frame(TexCache *c);
/* Texture VRAM in use: [0, bytes). Textures above it are dropped (the top can then be borrowed, e.g. as a
 * display capture target). */
void tex_cache_set_limit(TexCache *c, uint32_t bytes);
/* NULL: unsupported, too big, staging or VRAM full (stats.fails) */
const GeTex *tex_cache_get(TexCache *c, const TexDesc *d);
/* the game rewrote [start, start + size): textures loaded from there are dropped (reloaded on next use).
 * Their VRAM stays reserved until reclaimed (the frame being built may still use it). */
void tex_cache_invalidate_range(TexCache *c, const void *start, uint32_t size);

/* Textures built by the caller (not decoded from N64 memory), the key's fmt outside G_IM_FMT_*. prev: the
 * previous version (same key addr, fmt and size), whose VRAM the new one takes over unless used this frame. */
const GeTex *tex_cache_find(TexCache *c, const TexKey *k);
/* before a new texture is made: with less than TEX_STAGE_ROOM of staging left, what is there is copied to VRAM first.
 * The last picture stays on screen meanwhile (the pause menu opening: 163 new textures in 3 frames) */
#define TEX_STAGE_ROOM (33u * 1024u) /* the largest texture and its palette */
void tex_cache_room(TexCache *c);
uint8_t *tex_cache_stage(TexCache *c, uint32_t bytes); /* staging for the data and palette; NULL: full */
const GeTex *tex_cache_put(TexCache *c, const TexKey *k, const uint8_t *data, const TexPacked *p,
                           const uint16_t *pal, uint32_t pal_bytes, const GeTex *prev);

/* One image, several palettes: tex_cache_set_image names the texels of t (from tex_cache_put), and while an entry has
 * them tex_cache_put_pal makes a texture of the same texels with another palette (staged, 0: no such image or no room).
 * prev: the texture this one replaces, as in tex_cache_put. */
void tex_cache_set_image(const GeTex *t, uint32_t img_id);
int tex_cache_has_image(const TexCache *c, const uint8_t *addr, uint32_t img_id);
const GeTex *tex_cache_put_pal(TexCache *c, const TexKey *k, uint32_t img_id, const uint16_t *pal, uint32_t pal_bytes,
                               const GeTex *prev);

#endif
