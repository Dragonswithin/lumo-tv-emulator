/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The 28 hardware locks that the ARM, display and AV processors share.
 *
 * They are two banks of 14 words. A free lock reads one, and the read
 * claims it. It then reads zero until its owner writes a one. The stock
 * messages between the processors take lock 0 to set up their shared
 * block and lock 1 to hand out the others.
 *
 * hardware/lumo-bus.h sends every access to these words here. Each
 * processor is a process of its own and maps the same registers, so a
 * claim has to be a single exchange. */
#ifndef LUMO_LOCKS_H
#define LUMO_LOCKS_H

#define SX7_LOCK_BANK 56u       /* bytes */

/* The offset is into the shared registers. */
static inline bool sx7_lock_cell(uint32_t offset)
{
    return offset - 0x05024068u < SX7_LOCK_BANK || offset - 0x0001404cu < SX7_LOCK_BANK;
}

static inline uint32_t sx7_lock_claim(uint32_t *cell)
{
    return le32_to_cpu(qatomic_xchg(cell, 0));
}

static inline void sx7_lock_release(uint32_t *cell, uint32_t value)
{
    qatomic_store_release(cell, cpu_to_le32(value));
}

#endif
