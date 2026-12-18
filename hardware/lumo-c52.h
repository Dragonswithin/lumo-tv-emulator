/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Specializations for the M60-D1's single, fixed C52. */
#ifndef LUMO_C52_H
#define LUMO_C52_H

#include <stdint.h>
#include <typeinfo>
#include <cstddef>

/* Cache only plain writable TL/TH and RCAP cells. These special
 * function registers are unbanked for the life of the fixed C52.
 * Timer internals use get/set, which have no read/write callbacks.
 * All CPU accesses continue to use uCsim, including side effects. */
template<class Cell, class Byte>
struct SX7C52TimerByte {
    Cell *cell = nullptr;
    uint8_t *data = nullptr;

    template<class Flag>
    void bind(Cell *source, Flag read_only)
    {
        cell = source;
        data = (typeid(*cell) == typeid(Byte) && cell->get_width() == 8 &&
                cell->get_mask() == 255 && !cell->get_flag(read_only))
             ? static_cast<uint8_t *>(cell->get_data()) : nullptr;
    }

    unsigned get() const { return data ? *data : cell->get(); }

    unsigned set(unsigned value)
    {
        if (!data) {
            return cell->set(value);
        }
        *data = value;
        return *data;
    }
};

/* Cheap negative test for the eight interrupt sources of the C52.
 * Leave priorities, masking within an ISR, edge clearing and interrupt
 * entry to uCsim. The two serial and two Timer 2 sources share enables. */
static inline bool sx7a_c52_pending(uint8_t ie, uint8_t tcon, uint8_t scon, uint8_t t2con)
{
    unsigned external = (ie & 0x05) << 1;  /* EX0, EX1 -> IE0, IE1 */
    unsigned timers = (ie & 0x0a) << 4;    /* ET0, ET1 -> TF0, TF1 */
    return (tcon & (external | timers)) ||
           ((ie & 0x10) && (scon & 3)) || ((ie & 0x20) && (t2con & 0xc0));
}

/* The baud generator advances six counts per machine cycle. Between
 * carry events no other peripheral can observe the intermediate TL2
 * values. Stop at every carry and notify the UART on every overflow,
 * even when the reload produces multiple overflows in one cycle. */
template<class Cell, class Reload>
static inline void sx7a_c52_baud(Cell *low, Cell *high, int counts, Reload reload)
{
    while (counts > 0) {
        unsigned value = low->get();
        int room = 256 - value;
        if (counts < room) {
            low->set(value + counts);
            break;
        }
        counts -= room;
        low->set(0);
        if (!high->set(high->get() + 1)) {
            reload();
        }
    }
}

#endif
