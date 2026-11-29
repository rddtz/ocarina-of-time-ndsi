#ifndef FRAME_STATS_H
#define FRAME_STATS_H

#include <stdint.h>

#define FS_BUDGET_US 50000u /* one game logic update at 20 Hz */

typedef struct {
    uint32_t n, min_us, max_us, over_budget;
    uint64_t sum_us;
} FrameStats;

void fs_reset(FrameStats *s);
void fs_add(FrameStats *s, uint32_t us);
uint32_t fs_avg_us(const FrameStats *s);
uint32_t fs_ticks_delta(uint32_t start, uint32_t end); /* end - start, modular */
uint32_t fs_ticks_to_us(uint32_t ticks, uint32_t clock_hz);

#endif
