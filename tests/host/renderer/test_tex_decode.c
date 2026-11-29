#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "n64_gbi.h"
#include "tex_decode.h"

static uint8_t out[64 * 4];

static TexDesc desc(const uint8_t *src, int fmt, int siz, int w, int h, int line) {
    TexDesc d;
    memset(&d, 0, sizeof(d));
    d.addr = src;
    d.fmt = (uint8_t)fmt;
    d.siz = (uint8_t)siz;
    d.width = (uint16_t)w;
    d.height = (uint16_t)h;
    d.line_bytes = (uint16_t)line;
    return d;
}

static void expect(int texel, int r, int g, int b, int a) {
    const uint8_t *p = &out[texel * 4];
    if (p[0] != r || p[1] != g || p[2] != b || p[3] != a) {
        printf("texel %d: got %d %d %d %d want %d %d %d %d\n", texel, p[0], p[1], p[2], p[3], r, g, b, a);
        assert(0);
    }
}

static void test_rgba16(void) {
    static const uint8_t src[] = {0xF8, 0x01, 0x07, 0xC0};
    TexDesc d = desc(src, G_IM_FMT_RGBA, G_IM_SIZ_16b, 2, 1, 4);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 255, 0, 0, 255);
    expect(1, 0, 255, 0, 0);
}

static void test_rgba32(void) {
    static const uint8_t src[] = {0x11, 0x22, 0x33, 0x44};
    TexDesc d = desc(src, G_IM_FMT_RGBA, G_IM_SIZ_32b, 1, 1, 4);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 0x11, 0x22, 0x33, 0x44);
}

static void test_ia4(void) {
    static const uint8_t src[] = {0xFE};
    TexDesc d = desc(src, G_IM_FMT_IA, G_IM_SIZ_4b, 2, 1, 1);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 255, 255, 255, 255);
    expect(1, 255, 255, 255, 0);
}

static void test_ia8(void) {
    static const uint8_t src[] = {0xF8};
    TexDesc d = desc(src, G_IM_FMT_IA, G_IM_SIZ_8b, 1, 1, 1);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 255, 255, 255, 0x88);
}

static void test_ia16(void) {
    static const uint8_t src[] = {0x80, 0x40};
    TexDesc d = desc(src, G_IM_FMT_IA, G_IM_SIZ_16b, 1, 1, 2);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 0x80, 0x80, 0x80, 0x40);
}

static void test_i4(void) {
    static const uint8_t src[] = {0x8F};
    TexDesc d = desc(src, G_IM_FMT_I, G_IM_SIZ_4b, 2, 1, 1);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 0x88, 0x88, 0x88, 0x88);
    expect(1, 255, 255, 255, 255);
}

static void test_i8(void) {
    static const uint8_t src[] = {0x40};
    TexDesc d = desc(src, G_IM_FMT_I, G_IM_SIZ_8b, 1, 1, 1);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 0x40, 0x40, 0x40, 0x40);
}

static void test_ci4(void) {
    static const uint8_t src[] = {0x30};
    static uint16_t tlut[16];
    tlut[3] = 0xF801;
    TexDesc d = desc(src, G_IM_FMT_CI, G_IM_SIZ_4b, 1, 1, 1);
    d.tlut = tlut;
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 255, 0, 0, 255);
}

static void test_ci8(void) {
    static const uint8_t src[] = {200};
    static uint16_t tlut[256];
    tlut[200] = 0x07C1;
    TexDesc d = desc(src, G_IM_FMT_CI, G_IM_SIZ_8b, 1, 1, 1);
    d.tlut = tlut;
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 0, 255, 0, 255);
}

static void test_line_stride(void) {
    static const uint8_t src[12] = {0xF8, 0x01, 0x07, 0xC1, 0, 0, 0, 0, 0x00, 0x3F, 0xFF, 0xFF};
    TexDesc d = desc(src, G_IM_FMT_RGBA, G_IM_SIZ_16b, 2, 2, 8);
    assert(tex_decode_rgba8888(&d, out, 64) == 0);
    expect(0, 255, 0, 0, 255);
    expect(1, 0, 255, 0, 255);
    expect(2, 0, 0, 255, 255);
    expect(3, 255, 255, 255, 255);
}

static void test_decode_cap(void) {
    static const uint8_t src[64] = {0};
    TexDesc d = desc(src, G_IM_FMT_RGBA, G_IM_SIZ_16b, 4, 4, 8);
    memset(out, 0xAB, sizeof(out));
    assert(tex_decode_rgba8888(&d, out, 15) == -1);
    for (size_t i = 0; i < sizeof(out); i++) assert(out[i] == 0xAB);
}

static void test_unsupported(void) {
    static const uint8_t src[4] = {0};
    TexDesc d = desc(src, G_IM_FMT_YUV, G_IM_SIZ_16b, 1, 1, 2);
    assert(tex_decode_rgba8888(&d, out, 64) == -1);
    d = desc(src, G_IM_FMT_CI, G_IM_SIZ_8b, 1, 1, 1); /* CI without a palette */
    assert(tex_decode_rgba8888(&d, out, 64) == -1);
}

int main(void) {
    test_rgba16();
    test_rgba32();
    test_ia4();
    test_ia8();
    test_ia16();
    test_i4();
    test_i8();
    test_ci4();
    test_ci8();
    test_line_stride();
    test_decode_cap();
    test_unsupported();
    printf("test_tex_decode: 12 ok\n");
    return 0;
}
