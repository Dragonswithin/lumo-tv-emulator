/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host-only transition counters follow the four private timer words.
 * Each CPU has one writer. An odd counter means the last mode was secure.
 * Never read a guest message or alter a mode, interrupt or return value. */
#ifndef LUMO_MODES_H
#define LUMO_MODES_H

#include <stdbool.h>
#include <stdint.h>

#define SX7B_MODES_BASE (4096 + 4 * sizeof(uint32_t))

static void sx7b_mode_change(uint8_t *page, unsigned cpu, bool secure)
{
    if (!page || cpu >= 4) {
        return;
    }
    uint32_t *slot = (uint32_t *)(page + SX7B_MODES_BASE) + cpu;
    uint32_t last = le32_to_cpu(qatomic_read(slot));

    if ((last & 1u) != secure) {
        qatomic_set(slot, cpu_to_le32(last + 1u));
    }
}
#endif
