/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Demodulated NEC receiver on the 488 board's external interrupt 0.
 * The controller measures falling-edge intervals with its own timer.
 * A tap supplies one active-low frame. The TV's Screen Off shortcut
 * holds Mute with a bounded train of NEC repeat pulses. */
#ifndef LUMO_SX7A_IR_H
#define LUMO_SX7A_IR_H

#include <stdint.h>
#include <stdbool.h>
#include "lumo-link.h"

/* Nine 1/16 ms receiver timer counts per 562.5 us unit. The uploaded
 * decoder counts 9216 C52 oscillator ticks per receiver tick. This is
 * local to the IR timer and independent of the board wall-clock divisor. */
#define SX7_IR_UNIT (9ULL * 9216)
#define SX7_IR_HOLD_MUTE 0x80000000u
#define SX7_IR_REPEATS 49u

typedef struct {
    uint64_t due;
    uint32_t request, bits;
    unsigned edge;
    bool low;
} SX7Infrared;

static inline bool sx7_ir_key(uint8_t code)
{
    switch (code) {
#define SX7_KEY(name, wire, event) case wire:
#include "lumo-ir-keys.h"
#undef SX7_KEY
        return true;
    default:
        return false;
    }
}

/* Edges 0 and 1 delimit the leader. Pairs 2..65 encode the 32 bits
 * least significant bit first. 66 and 67 delimit the stop pulse. */
static inline bool sx7_ir_tick(SX7Infrared *ir, SX7Link *link, uint64_t ticks)
{
    if (!ir->edge) {
        uint32_t request = __atomic_load_n(&link->ir_request, __ATOMIC_ACQUIRE);
        uint8_t key = request;
        if (request == ir->request || !sx7_ir_key(key)) {
            return false;
        }
        ir->request = request;
        ir->bits = 0xfb04u | ((uint32_t)key << 16) | ((uint32_t)(key ^ 255) << 24);
        ir->due = ticks;
    }
    if (ticks < ir->due) {
        return false;
    }
    bool hold = (ir->request & (SX7_IR_HOLD_MUTE | 255u)) == (SX7_IR_HOLD_MUTE | 0x09u);
    unsigned end = 68u + (hold ? 4u * SX7_IR_REPEATS : 0u);
    if (ir->edge == end) {
        __atomic_store_n(&link->ir_complete, ir->request, __ATOMIC_RELEASE);
        ir->edge = 0;
        return false;
    }
    unsigned edge = ir->edge++;
    unsigned units;
    ir->low = !(edge & 1);
    if (edge < 2) {
        units = edge ? 8 : 16;
    } else if (edge + 1 == end) {
        /* Let the controller finish its key-release interval. */
        units = 300;
    } else if (edge == 67) {
        /* A complemented 32-bit NEC frame takes 121 units. Complete a
         * 192-unit period before the first 16 + 4 + 1 repeat code. */
        units = 71;
    } else if (edge >= 68) {
        static const unsigned repeat[] = {16, 4, 1, 171};
        units = repeat[(edge - 68) & 3];
    } else if (ir->low) {
        units = 1;
    } else {
        units = (ir->bits & 1) ? 3 : 1;
        ir->bits >>= 1;
    }
    ir->due += units * SX7_IR_UNIT;
    return true;
}
#endif
