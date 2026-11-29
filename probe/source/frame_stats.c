#include "frame_stats.h"

void fs_reset(FrameStats *s) {
    s->n = 0;
    s->min_us = UINT32_MAX;
    s->max_us = 0;
    s->over_budget = 0;
    s->sum_us = 0;
}

void fs_add(FrameStats *s, uint32_t us) {
    s->n++;
    s->sum_us += us;
    if (us < s->min_us) s->min_us = us;
    if (us > s->max_us) s->max_us = us;
    if (us > FS_BUDGET_US) s->over_budget++;
}

uint32_t fs_avg_us(const FrameStats *s) {
    return s->n ? (uint32_t)(s->sum_us / s->n) : 0;
}

uint32_t fs_ticks_delta(uint32_t start, uint32_t end) {
    return end - start;
}

uint32_t fs_ticks_to_us(uint32_t ticks, uint32_t clock_hz) {
    return (uint32_t)(((uint64_t)ticks * 1000000u) / clock_hz);
}
