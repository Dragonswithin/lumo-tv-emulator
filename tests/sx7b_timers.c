/* SPDX-License-Identifier: GPL-2.0-or-later */
/* GIC callbacks use little-endian host words in the monitor's second page. */
#include <assert.h>
#include <stdint.h>
#include <stddef.h>

#define le32_to_cpu(v) (v)
#define cpu_to_le32(v) (v)
#define qatomic_read(ptr) (*(ptr))
#define qatomic_set(ptr, v) (*(ptr) = (v))
#include "../hardware/lumo-timers.h"
#include "../hardware/lumo-modes.h"

uint8_t *sx7b_observation_page;

int main(void)
{
    static uint32_t storage[1033];
    uint32_t *counts = storage + 1024;
    uint32_t *modes = counts + 4;
    sx7b_timer_line(29, 1, 1);
    sx7b_timer_ack(29, 0);
    sx7b_mode_change(NULL, 0, true);
    sx7b_observation_page = (uint8_t *)storage;
    for (int i = 0; i < 4; i++) {
        sx7b_timer_line(29, 1 << i, 1);
        assert(counts[i] == SX7B_TIMER_HIGH);
        sx7b_timer_ack(29, i);
        assert(counts[i] == 1);
        sx7b_timer_line(29, 1 << i, 0);
        sx7b_timer_line(29, 1 << i, 1);
        assert(counts[i] == (SX7B_TIMER_HIGH | 1));
        sx7b_timer_line(29, 1 << i, 0);
        assert(counts[i] == 1);
    }
    sx7b_timer_line(27, 8, 1);
    sx7b_timer_line(29, 3, 1);
    sx7b_timer_line(29, 16, 1);
    sx7b_timer_ack(30, 0);
    sx7b_timer_ack(29, -1);
    sx7b_timer_ack(29, 4);
    for (int i = 0; i < 4; i++) {
        assert(counts[i] == 1);
    }
    counts[3] = UINT32_MAX;
    sx7b_timer_ack(29, 3);
    assert(counts[3] == 0);
    for (size_t i = 0; i < sizeof(storage) / sizeof(storage[0]); i++) {
        assert(storage[i] == (i >= 1024 && i < 1027));
    }
    sx7b_mode_change(sx7b_observation_page, 4, true);
    for (unsigned i = 0; i < 4; i++) {
        sx7b_mode_change(sx7b_observation_page, i, false);
        assert(modes[i] == 0);
        sx7b_mode_change(sx7b_observation_page, i, true);
        sx7b_mode_change(sx7b_observation_page, i, true);
        assert(modes[i] == 1);
        sx7b_mode_change(sx7b_observation_page, i, false);
        assert(modes[i] == 2);
        assert(counts[i] == (i != 3));
    }
    modes[2] = UINT32_MAX;
    sx7b_mode_change(sx7b_observation_page, 2, false);
    assert(modes[2] == 0 && modes[3] == 2 && modes[4] == 0);
    return 0;
}
