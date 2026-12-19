/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7 controller SRAM upload, byte mailboxes and notification wires.
 * On the SX7A 488 board the controller also outlives the main processor:
 * a restarted board reads back the bridge state the first start left. */
#ifndef LUMO_MCU_H
#define LUMO_MCU_H

#include "hw/misc/lumo-link.h"

#define MCU_BASE 0xf5000000u

typedef struct {
    SX7Link *link;
    uint32_t interrupts;
    uint32_t responses;
} SX7Controller;

static void controller_irq(SX7Controller *mc, qemu_irq *irq)
{
    SX7Link *link = mc->link;
    if (!link) {
        return;
    }
    /* The firmware strobes these lines for as little as one instruction.
     * Count rising edges on the controller side of the asynchronous bridge. */
    if (mc->responses != qatomic_load_acquire(&link->responses)) {
        mc->responses++;
        qemu_irq_pulse(irq[81 - 32]);
    }
    if (mc->interrupts != qatomic_load_acquire(&link->interrupts)) {
        mc->interrupts++;
        qemu_irq_pulse(irq[80 - 32]);
    }
}

#if defined(LUMO_SX7A_488) || defined(LUMO_SX7B_BOARD)
/* A board that starts beside a running controller must not replay the
 * interrupt edges of the start before it. The SX7B board uses this only
 * when its ARM cluster restarts beside a running controller. */
static void controller_attach(SX7Controller *mc)
{
    if (mc->link && qatomic_load_acquire(&mc->link->released)) {
        mc->responses = qatomic_load_acquire(&mc->link->responses);
        mc->interrupts = qatomic_load_acquire(&mc->link->interrupts);
    }
}
#endif

#ifdef LUMO_SX7A_488
/* Both stock boot stages read bit 0 here before they upload or release
 * the controller, and skip both when it is set. */
#define MCU_RUNNING 0x20u

/* The control byte and the host mailbox live on the controller's side of
 * the bridge. Other offsets keep their ordinary register storage. */
static bool controller_read(SX7Link *link, uint32_t addr, uint8_t *value)
{
    if (addr == 0) {
        *value = qatomic_read(&link->control);
    } else if (addr >= 0x10 && addr <= 0x1f) {
        *value = qatomic_read(&link->tx[addr - 0x10]);
    } else if (addr == MCU_RUNNING) {
        *value = qatomic_load_acquire(&link->released) != 0;
    } else {
        return false;
    }
    return true;
}
#endif

static void controller_write(SX7Link *link, uint32_t addr, uint8_t value)
{
    uint8_t old = qatomic_read(&link->control);
    if (addr >= 0x10 && addr <= 0x1f) {
        qatomic_set(&link->tx[addr - 0x10], value);
    } else if (addr == 3 && (old & 2)) {
        if (link->loaded >= SX7_ROM_BYTES) {
            error_report("Oversized SX7 controller upload");
            exit(1);
        }
        link->rom[link->loaded++] = value;
    } else if (addr == 0) {
        if ((old ^ value) & 8) {
            link->requests++;
        }
        if ((old ^ value) & 16) {
            link->acknowledgements++;
        }
        qatomic_store_release(&link->control, value);
        if (!(old & 1) && (value & 1)) {
            if (link->released || !link->loaded) {
                error_report("Unexpected SX7 controller reset");
                exit(1);
            }
            qatomic_store_release(&link->released, 1);
            /* Synchronize the independent time bases just once after reset.
             * Let the slower simulator execute its first 500,000 instructions
             * before ARM resumes. There is no check for a particular reply. */
            int64_t stop = g_get_monotonic_time() + 8000000;
            while (qatomic_load_acquire(&link->instructions) < 500000) {
                if (g_get_monotonic_time() >= stop) {
                    error_report("SX7 controller clock stalled");
                    exit(1);
                }
                g_usleep(500);
            }
        }
    }
}

#endif
