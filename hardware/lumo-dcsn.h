/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The guard of the register bus, which the stock kernel calls DCSN.
 *
 * Some register pages belong to secure code. The stock kernel keeps a list
 * of them and asks its secure monitor instead of touching them itself
 * (table at c0753ab0 of the 2026-12-21 dump). dcsn_secure_only is that list.
 *
 * Known from the kernel's interrupt handler: which words hold the address,
 * the initiator with the direction, and the status, and that a write to
 * DCSN_INT_CLEAR ends the interrupt (line 65). It prints "DSCN error/timeout".
 *
 * Assumed: a direct access by the normal world is refused, reads as zero,
 * changes nothing and is reported here with initiator 3 and status 1. The
 * first one stays until it is cleared, as in the memory guard. Which other
 * registers the guard refuses is unknown, so sim/sx7a_ledger.py lists the
 * ones that known software never uses.
 *
 * The words lie in the register file that all processors share. Callers hold
 * QEMU's global lock. */
#ifndef LUMO_DCSN_H
#define LUMO_DCSN_H

#include <stdbool.h>
#include <stdint.h>

#define DCSN_BASE 0xf5003000u
#define DCSN_IRQ  65u
enum {
    DCSN_ADDRESS = 0x00c, DCSN_INFO = 0x010,       /* read */
    DCSN_INT_DISABLE = 0xfd8, DCSN_INT_ENABLE = 0xfdc,
    DCSN_INT_STATUS = 0xfe0, DCSN_INT_ENABLED = 0xfe4,
    DCSN_INT_CLEAR = 0xfe8
};
#define DCSN_INFO_READ      (1u << 8)
#define DCSN_INFO_INITIATOR 24
#define DCSN_ARM_NORMAL     3u

/* May only secure code read, or write, this register? */
static inline bool dcsn_secure_only(uint32_t reg, bool write)
{
    switch (reg & 0xfffff000u) {
    case 0xf5002000u: case 0xf0016000u: case 0xfa000000u:
        return !write;
    case 0xf5003000u: case 0xf0017000u: case 0xfa001000u:
    case 0xf5005000u: case 0xf5008000u: case 0xf5036000u: /* the memory guard */
        return true;
    default:
        return (reg & 0xfffe0000u) == 0xf1040000u;
    }
}

/* `page` is the guard's page in the register file. */
static inline void dcsn_refuse(uint32_t *page, uint32_t reg, bool write)
{
    if (!page[DCSN_INT_STATUS / 4]) {
        page[DCSN_ADDRESS / 4] = reg;
        page[DCSN_INFO / 4] = DCSN_ARM_NORMAL << DCSN_INFO_INITIATOR | (write ? 0 : DCSN_INFO_READ);
        page[DCSN_INT_STATUS / 4] = 1;
    }
}

/* After a write to the guard's page. The kernel writes its selection to
 * DCSN_INT_ENABLED, which therefore keeps what it is given. */
static inline void dcsn_written(uint32_t *page, uint32_t offset, uint32_t value)
{
    if ((offset & ~3u) == DCSN_INT_CLEAR) {
        page[DCSN_INT_STATUS / 4] &= ~value;
    }
}

static inline bool dcsn_pending(const uint32_t *page)
{
    return page[DCSN_INT_STATUS / 4] & page[DCSN_INT_ENABLED / 4];
}

#endif
