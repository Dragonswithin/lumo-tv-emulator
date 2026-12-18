/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Passive Cortex-A9 private timer observation for the isolated graphics
 * board. Store a single host-only word per core. No interrupt changes. */
#ifndef LUMO_TIMERS_H
#define LUMO_TIMERS_H

#include <stdint.h>

extern uint8_t *sx7b_observation_page;

#define SX7B_TIMER_BASE 4096
#define SX7B_TIMER_HIGH UINT32_C(0x80000000)

static void sx7b_timer_line(int irq, int target, int level)
{
    if (irq != 29 || !sx7b_observation_page) {
        return;
    }
    for (unsigned i = 0; i < 4; i++) {
        if (target == (1 << i)) {
            uint32_t *word = (uint32_t *)(sx7b_observation_page + SX7B_TIMER_BASE) + i;
            uint32_t value = le32_to_cpu(qatomic_read(word)) & ~SX7B_TIMER_HIGH;

            /* An input can drop before the GIC accepts it. */
            qatomic_set(word, cpu_to_le32(value | (level ? SX7B_TIMER_HIGH : 0)));
            break;
        }
    }
}

static void sx7b_timer_ack(int irq, int cpu)
{
    if (irq == 29 && cpu >= 0 && cpu < 4 && sx7b_observation_page) {
        uint32_t *word = (uint32_t *)(sx7b_observation_page + SX7B_TIMER_BASE) + cpu;
        uint32_t value = le32_to_cpu(qatomic_read(word));

        qatomic_set(word, cpu_to_le32((value + 1u) & ~SX7B_TIMER_HIGH));
    }
}

#endif
