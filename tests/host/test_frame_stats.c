#include <assert.h>
#include <stdio.h>
#include "frame_stats.h"

static void test_empty(void) {
    FrameStats s;
    fs_reset(&s);
    assert(s.n == 0);
    assert(fs_avg_us(&s) == 0);
}

static void test_basic(void) {
    FrameStats s;
    fs_reset(&s);
    fs_add(&s, 10000);
    fs_add(&s, 20000);
    fs_add(&s, 30000);
    assert(s.min_us == 10000);
    assert(s.max_us == 30000);
    assert(fs_avg_us(&s) == 20000);
    assert(s.n == 3);
}

static void test_budget(void) {
    FrameStats s;
    fs_reset(&s);
    fs_add(&s, 49999);
    fs_add(&s, 50000);
    fs_add(&s, 50001);
    assert(s.over_budget == 1);
}

static void test_wrap(void) {
    assert(fs_ticks_delta(0xFFFFFFF0u, 0x10u) == 0x20u);
}

static void test_us(void) {
    assert(fs_ticks_to_us(33513982u, 33513982u) == 1000000u);
    assert(fs_ticks_to_us(33514u, 33513982u) == 1000u);
}

int main(void) {
    test_empty();
    test_basic();
    test_budget();
    test_wrap();
    test_us();
    printf("frame_stats: 5 passed\n");
    return 0;
}
