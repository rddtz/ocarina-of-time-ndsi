#ifndef TEX_CACHE_H
#define TEX_CACHE_H

#include <stdint.h>
#include "ge_backend.h"
#include "tex_decode.h"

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
} TexKey;

typedef struct {
    TexKey key;
    GeTex tex;
    uint32_t bytes;
    uint32_t pal_bytes; /* 0: no palette of its own */
    uint32_t last_frame;
    uint8_t used;
} TexEntry;

typedef struct {
    uint32_t hits, misses, uploads, fails;
    uint32_t fail_decode, fail_pack, fail_vram; /* breakdown of fails */
} TexCacheStats;

typedef struct TexCache {
    const GeBackend *be;
    TexEntry e[TEX_CACHE_ENTRIES];
    int16_t slot[TEX_HASH_SLOTS]; /* key hash -> entry index, -1 empty; may point at reused entries */
    uint32_t inserts;             /* since the last rebuild of slot[] */
    uint32_t ring;       /* next VRAM offset */
    uint32_t pal_ring;   /* next palette VRAM offset */
    uint32_t vram_bytes; /* texture VRAM size in use */
    uint32_t frame;
    uint32_t stage_used;
    TexCacheStats stats;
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
/* NULL: unsupported, too big, staging or VRAM full (stats.fails) */
const GeTex *tex_cache_get(TexCache *c, const TexDesc *d);

#endif
