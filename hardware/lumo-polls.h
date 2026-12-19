/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host counters for the two ARM bus addresses repeatedly read before the
 * group 215 "Turing TimeOUT" message. The register semantics are unknown.
 * No access to register contents and no change to the bus response. */
#ifndef LUMO_SX7A_POLLS_H
#define LUMO_SX7A_POLLS_H

/* Leave the four timer and four mode words at 4096..4127 untouched. */
#define SX7A_TLS_ACTIVE 4156u
#define SX7A_POLL_COUNTS 4160u
#define SX7A_POLL_A 0xf104425cu
#define SX7A_POLL_B 0xf10443e0u

static inline void sx7a_count_poll(uint8_t *page, uint32_t reg, unsigned cpu)
{
    if (!page || cpu >= 4 || (reg != SX7A_POLL_A && reg != SX7A_POLL_B)) {
        return;
    }
    /* One writer per pair. Wrap naturally, like the timer counters. */
    unsigned offset = SX7A_POLL_COUNTS + 8u * cpu + 4u * (reg == SX7A_POLL_B);
    sx7_put(page, offset, 4, sx7_get(page, offset, 4) + 1u);
}
#endif
