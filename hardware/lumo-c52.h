/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Specializations for the M60-D1's single, fixed C52. sx7a-c52.patch and
 * lumo-8052.h call them from uCsim: cached timer cells, a cheap interrupt
 * test, the baud generator, and the pin and interrupt of the HDMI-CEC wire. */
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

/* Cheap negative test for the eight standard interrupt sources of a C52.
 * Leave priorities, masking within an ISR, edge clearing and interrupt
 * entry to uCsim. The two serial and two Timer 2 sources share enables. */
static inline bool sx7a_c52_pending(uint8_t ie, uint8_t tcon, uint8_t scon, uint8_t t2con)
{
    unsigned external = (ie & 0x05) << 1;  /* EX0, EX1 -> IE0, IE1 */
    unsigned timers = (ie & 0x0a) << 4;    /* ET0, ET1 -> TF0, TF1 */
    return (tcon & (external | timers)) ||
           ((ie & 0x10) && (scon & 3)) || ((ie & 0x20) && (t2con & 0xc0));
}

/* Level of each port 0 pin as the program reads it. Pin 7 is the
 * HDMI-CEC wire, which the program drives and samples in software. Bit 7
 * of SFR 0xd2 enables that pin's driver. To look for an acknowledgement
 * the program pulls the wire low, clears the enable and reads the pin,
 * so a released pin follows the bus and not the level it last drove.
 * pins holds the outside levels. On the wire that is what the virtual
 * devices of lumo-cec.h leave of it. The outside levels of the other pins
 * while released are not known, and they keep the simulator's rule of
 * latch and pin. */
static inline unsigned sx7a_c52_port0(unsigned latch, unsigned pins, unsigned enable)
{
    return (latch | (~enable & 0x80u)) & pins & 0xffu;
}

/* Whether the program itself pulls the CEC wire low. A pin that it drives
 * high counts as released, because the wire is open drain for the others. */
static inline bool sx7a_c52_pulls(unsigned latch, unsigned enable)
{
    return ~latch & enable & 0x80u;
}

/* The CEC wire's own interrupt, vector 0x4b. Bit 3 of SFR 0xe8 enables it
 * and bit 7 of SFR 0xf3 selects the wire's level that requests it: set for
 * low, clear for high. The program waits for one edge after the other by
 * inverting that bit at the end of its handler, which also ends the request
 * here. A request by level is an assumption. The part could latch edges
 * instead, but the program clears no such latch. */
static inline bool sx7a_c52_wire_request(unsigned enable, unsigned select, unsigned port0)
{
    return (enable & 0x08u) && ((select ^ port0) & 0x80u);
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
