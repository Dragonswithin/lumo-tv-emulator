/* SPDX-License-Identifier: GPL-2.0-or-later */
/* AV-core side of the SX7A's VP9 decoder, a Hantro G2 without a processor
 * of its own. This header owns the block's state register and interrupt as
 * the AV firmware sees them, the identity words, and three host-only words
 * shared with the decoder process. That process does all the work
 * (hardware/avd-g2.h). Every other register is a plain register-file word:
 * the firmware sets them up for each frame and the process reads them.
 *
 * A frame starts with a write to STATE that has START set. RUNS counts
 * starts and ends, so it is odd while a frame is due. The process answers
 * with a result in STATUS and then the number of the run in DONE. Only this
 * side changes STATE: at the next look it clears START and sets RAISED and
 * the result. The interrupt is pending while RAISED is set and MASKED is
 * not. A write without START gives up on a frame that is still due, and an
 * answer that comes too late no longer counts.
 *
 * The identity words say what the block can do. The decoder process fills
 * them in at its start, so without one the firmware finds no VP9 decoder and
 * refuses such streams. The firmware stores its whole register image for
 * every frame, these words included, and they must keep their values.
 *
 * The CPU thread holds the device lock for every call. Register numbers and
 * bits have the meaning that the mainline Linux hantro driver documents for
 * older versions of the part, as far as the stock firmware uses them. */
#ifndef LUMO_G2_H
#define LUMO_G2_H

#include "lumo-avd.h"

#define G2_BASE   0x11010000u
#define G2_BYTES  0x400u
#define G2_STATE  (G2_BASE + 4)
#define G2_START  0x00000001u
#define G2_MASKED 0x00000010u
#define G2_RAISED 0x00000100u
#define G2_READY  0x00001000u
#define G2_ERROR  0x00010000u
#define G2_RESULT 0x0007f800u
#define G2_IRQ    30u

/* Word indexes at AVD_PAGE, behind those of the HEVC decoder
 * (hardware/lumo-vdsp.h). The core writes RUNS and the process the others. */
enum { G2_RUNS = 14, G2_DONE, G2_STATUS };

/* Product number, then the largest width (11 bits, plus 2048 for each step
 * of 54[15:14]), VP9 support (54[4:3]) and the largest height. The size is
 * that of the frame pool in the stock firmware, not a measured value. */
static const struct { uint32_t number, value; } g2_identity[] = {
    {0, 0x67320000}, {50, 3840 - 2048}, {54, 1u << 14 | 1u << 3}, {56, 2160}, {60, 0},
};

/* state is the cell of the STATE register in the register file. */
typedef struct {
    uint32_t *words, *state;
} SX7G2;

/* True for any byte of an identity word. */
static inline bool g2_fixed(uint32_t reg)
{
    if (reg - G2_BASE < G2_BYTES) {
        for (unsigned i = 0; i < sizeof(g2_identity) / sizeof(*g2_identity); i++) {
            if ((reg - G2_BASE) / 4 == g2_identity[i].number) {
                return true;
            }
        }
    }
    return false;
}

/* Handle one complete 32-bit AV CPU store after it reached the register
 * file. Returns true when the interrupt input may have changed. */
static inline bool g2_write(SX7G2 *d, uint32_t reg, uint32_t value)
{
    if (reg != G2_STATE || !d->words) {
        return false;
    }
    bool due = __atomic_load_n(d->words + G2_RUNS, __ATOMIC_RELAXED) & 1;
    if (value & G2_START) {
        __atomic_add_fetch(d->words + G2_RUNS, due ? 2 : 1, __ATOMIC_SEQ_CST);
        avd_wake(d->words);
    } else if (due) {
        __atomic_add_fetch(d->words + G2_RUNS, 1, __ATOMIC_SEQ_CST);
    }
    return true;
}

/* Take over a finished frame, then return the level of the interrupt. */
static inline bool g2_pending(SX7G2 *d)
{
    if (!d->words) {
        return false;
    }
    uint32_t state = __atomic_load_n(d->state, __ATOMIC_RELAXED);
    uint32_t run = __atomic_load_n(d->words + G2_RUNS, __ATOMIC_RELAXED);
    if ((run & 1) && __atomic_load_n(d->words + G2_DONE, __ATOMIC_ACQUIRE) == run) {
        state = (state & ~(G2_START | G2_RESULT)) | G2_RAISED | (d->words[G2_STATUS] & G2_RESULT);
        __atomic_store_n(d->state, state, __ATOMIC_RELAXED);
        __atomic_add_fetch(d->words + G2_RUNS, 1, __ATOMIC_SEQ_CST);
    }
    return (state & G2_RAISED) && !(state & G2_MASKED);
}

static inline void g2_reset(SX7G2 *d)
{
    if (d->words) {
        __atomic_store_n(d->state, 0, __ATOMIC_RELAXED);
        g2_write(d, G2_STATE, 0);
    }
}

#endif
