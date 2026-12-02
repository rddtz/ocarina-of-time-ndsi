/* Skeleton seams. F3DEX2 transforms a vertex when G_VTX loads it, so a triangle may join vertices loaded under
 * different matrices: Link's hat (gLinkChildHatNearDL) loads 6 vertices under the head matrix, then loads the hat
 * matrix and draws 13 triangles on them; the head, the neck and the limbs of every flex skeleton do the same
 * (about 140 seams a frame in the Kokiri bench). The DS kept model-space vertices and transformed them with the
 * modelview of the triangle, so those vertices moved with the new matrix: holes in the back of Link's hat, the
 * face showing through. A G_VTX followed right away by G_MTX is a seam: its vertices are re-expressed in the new
 * modelview, v' = (v * old - t) * R^-1 (row vectors, R and t the new matrix's 3x3 and translation; the rows of R
 * taken as orthogonal, as the skeletons build them: R^-1 = R^T with column i over |row i|^2). (Testing
 * first whether a seam moves by half a pixel skipped few of them: most do.) Seams only: main RAM. */
#include "rsp_decode.h"
#include "rsp_rebase.h"
#ifdef ARM9
#include <nds.h>
#define DIV64(n, d) div64((n), (d))
#else
#define DIV64(n, d) ((n) / (d))
#endif

static int32_t iabs(int32_t v) { return v < 0 ? -v : v; }

static void apply(RspState *st, const int64_t t[4][3]) {
    for (int k = st->pend_lo; k < st->pend_lo + st->pend_n; k++) {
        RspVtx *v = &st->vtx[k];
        int16_t o[3];
        for (int i = 0; i < 3; i++) {
            int64_t q = ((int64_t)v->v.x * t[0][i] + (int64_t)v->v.y * t[1][i] + (int64_t)v->v.z * t[2][i] + t[3][i] +
                         0x8000) >> 16;
            o[i] = q > 32767 ? 32767 : q < -32768 ? -32768 : (int16_t)q;
        }
        v->v.x = o[0], v->v.y = o[1], v->v.z = o[2];
        v->stamp = 0;
    }
}

/* the skeletons' case: 3x3 entries under 2^14 (scale under 1/4: 32-bit dot products) and rows of one length
 * within 1/128: one reciprocal, kept while the row length repeats (one skeleton's scale), corrected per row to
 * first order. 0 when the matrices are not of that kind. */
static int rebase_fast(RspState *st, const int32_t old[16], const int32_t *m) {
    int32_t mx = 0;
    for (int i = 0; i < 12; i++) mx |= iabs(m[i]) | iabs(old[i]);
    if (mx >= 1 << 14) return 0;
    int32_t n[3];
    for (int i = 0; i < 3; i++) n[i] = m[i * 4] * m[i * 4] + m[i * 4 + 1] * m[i * 4 + 1] + m[i * 4 + 2] * m[i * 4 + 2];
    if (n[0] <= 0 || iabs(n[1] - n[0]) > n[0] >> 7 || iabs(n[2] - n[0]) > n[0] >> 7) return 0;
    static int32_t sN, sRecip;
    static int sE;
    if (n[0] != sN) {
        sE = 29 + (32 - __builtin_clz((uint32_t)n[0])); /* recip = 2^e / n, 2^29..2^30 */
        sRecip = DIV64((int64_t)1 << sE, n[0]), sN = n[0];
    }
    int down = sE - 16; /* dot (.32) * recip >> down: s15.16 */
    int64_t t[4][3];
    for (int i = 0; i < 3; i++) {
        const int32_t *ri = &m[i * 4];
        /* 1 / n_i = (1 / n_0) * (1 + (n_0 - n_i) / n_0) to first order */
        int64_t recip = sRecip + ((((int64_t)(n[0] - n[i]) * sRecip) >> 30) * sRecip >> (sE - 30));
        for (int r = 0; r < 3; r++) {
            int32_t dot = old[r * 4] * ri[0] + old[r * 4 + 1] * ri[1] + old[r * 4 + 2] * ri[2];
            t[r][i] = ((int64_t)dot * recip) >> down;
        }
        int64_t dot = (int64_t)(old[12] - m[12]) * ri[0] + (int64_t)(old[13] - m[13]) * ri[1] +
                      (int64_t)(old[14] - m[14]) * ri[2];
        t[3][i] = ((dot >> 16) * recip) >> (down - 16);
    }
    apply(st, t);
    return 1;
}

static void rebase(RspState *st, const int32_t old[16]) {
    const int32_t *m = st->model[st->model_top];
    if (rebase_fast(st, old, m)) return;
    for (int i = 0; i < 12; i++) /* keeps the products below in 64 bits */
        if (m[i] > (1 << 24) || m[i] < -(1 << 24) || old[i] > (1 << 24) || old[i] < -(1 << 24)) return;
    int64_t t[4][3]; /* T = old * R^-1 (rows 0-2) and (old_t - t) * R^-1 (row 3), s15.16 */
    for (int i = 0; i < 3; i++) {
        const int32_t *ri = &m[i * 4];
        int64_t n = (int64_t)ri[0] * ri[0] + (int64_t)ri[1] * ri[1] + (int64_t)ri[2] * ri[2]; /* .32 */
        if (n <= 0) return;
        int sh = 0; /* n >> sh fits the divider's 32-bit divisor */
        while (n >> sh > 0x3FFFFFFF) sh++;
        int32_t den = (int32_t)(n >> sh);
        int e = 29 + (32 - __builtin_clz((uint32_t)den)); /* recip = 2^e / den, 2^29..2^30 */
        if (e > 62) return;
        int64_t recip = DIV64((int64_t)1 << e, den);
        int down = e + sh - 16; /* dot (.32) * recip >> down: s15.16 */
        for (int r = 0; r < 4; r++) {
            int64_t dot = 0;
            for (int j = 0; j < 3; j++) dot += (int64_t)(r < 3 ? old[r * 4 + j] : old[12 + j] - m[12 + j]) * ri[j];
            int64_t q = dot < 0 ? -dot : dot;
            int pre = 0; /* dot * recip must stay in 64 bits */
            while (q >> pre > ((int64_t)1 << 32)) pre++;
            if (pre > down) return;
            int64_t v = ((dot >> pre) * recip) >> (down - pre);
            t[r][i] = v;
        }
    }
    apply(st, t);
}

void rsp_seam(RspState *st, const int32_t old[16]) {
#ifdef RSP_NO_SEAM
    st->pend_n = 0;
    return;
#endif
    if (st->pend_lo + st->pend_n <= RSP_VTX_MAX) rebase(st, old);
    st->pend_n = 0;
}
