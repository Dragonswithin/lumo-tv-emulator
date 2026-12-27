/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The two banks of read side registers in each picture processor.
 *
 * A picture processor keeps the settings of its scaler and the addresses of
 * its stored frames twice. The display firmware writes the bank that is not
 * in use, sets bit 14 of the word at +0x7f0 and waits until bit 31 of the
 * status word at +0x2ff8 names the other bank. It asks only if the bank it
 * wants differs from the one in use, so each request changes the bank once.
 * Without an answer it repeats the request about every 135 ms, and the next
 * change of the picture waits more than half a second for it.
 *
 * lumo-media.c reports each write to banks_write(), and proc_tick() in
 * lumo-panel.h calls banks_frame() at a frame edge of the processor. Both
 * run under the device lock and use the register functions of their includer.
 * lumo-panel.h also tells the host the bank in use, for sim/sx7a_window.py.
 *
 * Read in the firmware: both positions, the request and the wait for bit 14
 * to become 0 again. Assumed: the change happens at the next frame edge, and
 * the chip itself clears the bit then. The write side has a pair of banks
 * too, with its state in bit 20 of 0x1960403c. The firmware did not change
 * those in any observed picture, and they are not modelled. */
#ifndef LUMO_BANKS_H
#define LUMO_BANKS_H

#define BANK_REQUEST 0x7f0u  /* offsets in a picture processor */
#define BANK_CHANGE  (1u << 14)
#define BANK_STATUS  0x2ff8u
#define BANK_SECOND  (1u << 31)

typedef struct {
    bool high;   /* the request bit after the last write */
    bool asked;  /* a request since the last frame edge */
} SX7Banks;

/* After a write to any register of the processor at `base`. */
static inline void banks_write(SX7Banks *banks, uint8_t *registers, uint32_t base, uint32_t reg)
{
    if ((reg & ~3u) != base + BANK_REQUEST) {
        return;
    }
    bool high = sx7_get(registers, base + BANK_REQUEST, 4) & BANK_CHANGE;
    banks->asked |= high && !banks->high;
    banks->high = high;
}

static inline void banks_frame(SX7Banks *banks, uint8_t *registers, uint32_t base)
{
    if (!banks->asked) {
        return;
    }
    *banks = (SX7Banks){0};
    sx7_put(registers, base + BANK_STATUS, 4, sx7_get(registers, base + BANK_STATUS, 4) ^ BANK_SECOND);
    sx7_put(registers, base + BANK_REQUEST, 4, sx7_get(registers, base + BANK_REQUEST, 4) & ~BANK_CHANGE);
}

#endif
