/* Host tool of tools/mksnd.py: N64 audio samples (VADPCM, 4 or 2 bits per sample) -> DS hardware IMA-ADPCM.
 * As the SM64 DSi port converts its samples (Hydr8gon/sm64: sox + adpcm-xq, a full-rate and a half-rate copy),
 * with one addition: a DS channel loops on whole words (8 samples), so a looped sample is resampled by the ratio
 * that makes its loop a multiple of 8 samples and starts it on a word; the playback rate is corrected by the ratio.
 *
 * usage: dssnd ROM < jobs > out     job line: codec rom_addr loop_start loop_end looped book_rom_addr
 * out, per job: two copies (rate 1, 1/2) of { u32 bytes, u32 loop_word (0 = one shot), u32 ratio (16.16), data } */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adpcm-xq/adpcm-lib.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define TAPS 16 /* half width of the resampling kernel, in zero crossings */

static uint8_t *rom;
static size_t rom_size;

static int32_t be16(size_t o) { return (int16_t)(rom[o] << 8 | rom[o + 1]); }
static int32_t be32(size_t o) { return (int32_t)((uint32_t)rom[o] << 24 | rom[o + 1] << 16 | rom[o + 2] << 8 | rom[o + 3]); }
static int clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

/* the decoder of game/port/src/audio_microcode.c (adpcm_dec_scalar) */
static int16_t *vadpcm_decode(int small, size_t addr, int n, size_t book) {
    int frames = (n + 15) / 16, order = be32(book), npred = be32(book + 4);
    int16_t *buf = calloc((size_t)frames * 16 + 2, 2), *out = buf + 2;
    const uint8_t *in = rom + addr;
    if (order != 2) { fprintf(stderr, "dssnd: codebook order %d\n", order); exit(1); }
    for (int f = 0; f < frames; f++) {
        int shift = *in >> 4, p = *in++ & 7;
        if (p >= npred) p = 0;
        for (int g = 0; g < 2; g++) {
            int ins[8], prev1 = out[-1], prev2 = out[-2];
            size_t t0 = book + 8 + (size_t)p * 32, t1 = t0 + 16;
            for (int j = 0; j < 8; j++) {
                int v = small ? in[j >> 2] >> (6 - 2 * (j & 3)) & 3 : in[j >> 1] >> (4 - 4 * (j & 1)) & 15;
                ins[j] = (int16_t)((small ? (v ^ 2) - 2 : (v ^ 8) - 8) * (1 << shift));
            }
            in += small ? 2 : 4;
            for (int j = 0; j < 8; j++) {
                int acc = be16(t0 + 2 * j) * prev2 + be16(t1 + 2 * j) * prev1 + ins[j] * 2048;
                for (int k = 0; k < j; k++) acc += be16(t1 + 2 * (j - k - 1)) * ins[k];
                *out++ = (int16_t)clamp16(acc >> 11);
            }
        }
    }
    memmove(buf, buf + 2, (size_t)frames * 32);
    return buf;
}

typedef struct {
    const int16_t *x;
    int start, end, looped;
} Src;
static double src_at(const Src *s, long i) {
    if (i < 0) return 0;
    if (i >= s->end) {
        if (!s->looped) return 0;
        i = s->start + (i - s->end) % (s->end - s->start);
    }
    return s->x[i];
}
/* The N64 resamples every note with a 4-tap kernel (resample_table, audio_microcode.c) that dulls the top of the
 * band: -2.3 dB at half of it, -7.4 dB at its end. The DS does not interpolate, so the samples get that response
 * here: least squares fit to the rms gain over the 64 phases. */
static int16_t *n64_response(const Src *s) {
    static const double c[5] = { 0.74321, 0.14062, -0.01453, 0.00286, -0.00072 };
    int16_t *y = malloc((size_t)(s->end + 1) * 2);
    for (int i = 0; i < s->end; i++) {
        double v = c[0] * s->x[i];
        for (int k = 1; k < 5; k++) v += c[k] * (src_at(s, i - k) + src_at(s, i + k));
        y[i] = (int16_t)clamp16((int)floor(v + 0.5));
    }
    return y;
}
/* value at a fractional position, band limited to cut (1 = the source's own band) */
static double sinc_at(const Src *s, double pos, double cut) {
    double w = TAPS / cut, sum = 0, norm = 0;
    for (long i = (long)ceil(pos - w); i <= (long)floor(pos + w); i++) {
        double d = pos - i, t = d * cut * M_PI;
        double k = (fabs(t) < 1e-9 ? 1 : sin(t) / t) * (0.5 + 0.5 * cos(M_PI * d / w));
        sum += k * src_at(s, i), norm += k;
    }
    return sum / norm;
}

static void put32(uint32_t v) { fwrite(&v, 4, 1, stdout); } /* little-endian hosts only */

static void convert(const Src *s, double rate) {
    double ratio = rate, lead = 0;
    int n, loop_word = 0;
    if (s->looped) {
        int len = s->end - s->start, out_len = (int)floor(len * rate / 8 + 0.5) * 8, first;
        if (out_len < 8) out_len = 8;
        ratio = (double)out_len / len;
        first = (int)ceil(s->start * ratio / 8 - 1e-9) * 8; /* where the loop starts, on a word */
        lead = first - s->start * ratio;
        n = first + out_len;
        loop_word = 1 + first / 8; /* word 0 is the ADPCM header */
    } else {
        n = ((int)ceil(s->end * rate) + 7) / 8 * 8;
    }
    int16_t *pcm = malloc((size_t)(n + 1) * 2), *dec = malloc((size_t)(n + 1) * 2);
    double cut = ratio < 1 ? ratio : 1;
    pcm[0] = 0; /* the DS decoder starts from the header's value: the first nibble is the first sample */
    for (int i = 0; i < n; i++) {
        double pos = (i - lead) / ratio, r = floor(pos + 0.5);
        double v = ratio == 1 && fabs(pos - r) < 1e-9 ? src_at(s, (long)r) : sinc_at(s, pos, cut);
        pcm[i + 1] = (int16_t)clamp16((int)floor(v + 0.5));
    }
    int32_t delta[2] = { 0, 0 };
    int m = n < 32 ? n : 32;
    for (int i = 0; i < m; i++) delta[0] += abs(pcm[i + 1] - pcm[i]);
    delta[0] /= m;
    size_t bytes = 0;
    uint8_t *out = malloc((size_t)n / 2 + 16);
    void *enc = adpcm_create_context(1, 3, NOISE_SHAPING_OFF, delta);
    adpcm_encode_block(enc, out, &bytes, pcm, n + 1);
    adpcm_free_context(enc);
    adpcm_decode_block(dec, out, bytes, 1);
    double sig = 1, err = 1;
    for (int i = 1; i <= n; i++) sig += (double)pcm[i] * pcm[i], err += (double)(pcm[i] - dec[i]) * (pcm[i] - dec[i]);
    fprintf(stderr, "snr %.1f\n", 10 * log10(sig / err));
    put32((uint32_t)bytes), put32((uint32_t)loop_word), put32((uint32_t)floor(ratio * 65536 + 0.5));
    fwrite(out, 1, bytes, stdout);
    free(pcm), free(dec), free(out);
}

int main(int argc, char **argv) {
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) { fprintf(stderr, "usage: dssnd ROM < jobs > out\n"); return 1; }
    fseek(f, 0, SEEK_END), rom_size = (size_t)ftell(f), rewind(f);
    rom = malloc(rom_size);
    if (fread(rom, 1, rom_size, f) != rom_size) return 1;
    fclose(f);
    int codec, start, end, looped;
    unsigned long addr, book;
    while (scanf("%d %lu %d %d %d %lu", &codec, &addr, &start, &end, &looped, &book) == 6) {
        int16_t *x = vadpcm_decode(codec == 3, addr, end, book);
        Src s = { x, start, end, looped };
        int16_t *y = n64_response(&s);
        s.x = y;
        convert(&s, 1), convert(&s, 0.5);
        free(x), free(y);
    }
    return 0;
}
