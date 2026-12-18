/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controller bus inferred from the two guests' power-on sequences.
 * Only the observed byte lanes of the fixed panel port are connected. */
#ifndef LUMO_LAMP_H
#define LUMO_LAMP_H

#include "lumo-link.h"

template <typename RAM>
#ifdef LUMO_SX7A_488
static void lamp_cycle(RAM *ram, SX7Link *link, uint8_t *port)
#else
static void lamp_cycle(RAM *ram, SX7Link *link)
#endif
{
    uint8_t control = ram->get(0xf01c);
    uint8_t command = control & 7;
    if (!command) {
        return;
    }
    uint8_t lanes = ram->get(0xf01e) & 15;
    uint32_t target = 0;
    for (unsigned i = 0; i < 4; ++i) {
        target |= (uint32_t)ram->get(0xf010 + i) << (8 * i);
    }
    uint8_t status = 0;
#ifdef LUMO_SX7A_488
    /* The 488 display core and the 8052 exchange bytes in both directions.
     * Use the actual shared cells, without synthesizing a reply. */
    unsigned lane = target & 3;
    if ((target == 0x1500e8b8 || target == 0x1500e8ba) && lanes == (1u << lane)) {
        if (command == 2) {
            ram->set(0xf018 + lane, __atomic_load_n(port + lane, __ATOMIC_ACQUIRE));
            __atomic_add_fetch(&link->lamp_reads, 1u, __ATOMIC_RELEASE);
            status = 1;
        } else if (command == 1) {
            __atomic_store_n(port + lane, ram->get(0xf014 + lane), __ATOMIC_RELEASE);
            __atomic_add_fetch(&link->panel_writes, 1u, __ATOMIC_RELEASE);
            status = 1;
        }
    }
#else
    /* SX7B uses a single output byte. Reads see the last latched value. */
    if (target == 0x1500e8b9 && lanes == 2) {
        if (command == 2) {
            uint8_t value = __atomic_load_n(&link->lamp, __ATOMIC_ACQUIRE);
            ram->set(0xf019, value);
            __atomic_add_fetch(&link->lamp_reads, 1, __ATOMIC_RELEASE);
            status = 1;
        } else if (command == 1) {
            uint8_t value = ram->get(0xf015);
            uint32_t old = __atomic_load_n(&link->lamp, __ATOMIC_RELAXED);
            __atomic_store_n(&link->lamp, ((old + 256u) & ~255u) | value, __ATOMIC_RELEASE);
            status = 1;
        }
    }
#endif
    ram->set(0xf01d, status);
    ram->set(0xf01c, control & 0xf8);
}
#endif
