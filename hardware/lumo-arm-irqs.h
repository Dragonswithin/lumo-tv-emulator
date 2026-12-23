/* SPDX-License-Identifier: GPL-2.0-or-later */
/* How often the four ARM cores accepted each interrupt line.
 *
 * The interrupt controller (hardware/sx7a-arm-irqs.patch) calls
 * arm_irq_count() once for every acknowledgment, under QEMU's big lock. An
 * ARM Linux guest counts its interrupts at the same point, so a line here
 * compares with the sum of its columns in /proc/interrupts, on the emulator
 * or on a TV. Lines 0-15 are the signals between cores and 29 is the timer
 * of each core.
 *
 * The counters are host-only words in the sx7video file. They wrap, and a
 * cold boot clears them. sim/board_counters.py reads them for the board
 * monitor. Nothing in the guest depends on them. */
#ifndef LUMO_ARM_IRQS_H
#define LUMO_ARM_IRQS_H

#include <stdint.h>

extern uint8_t *sx7b_observation_page; /* sx7video, or NULL */

#define ARM_IRQS      0x9000u
#define ARM_IRQ_LINES 192u

static void arm_irq_count(int irq)
{
    if (irq >= 0 && irq < (int)ARM_IRQ_LINES && sx7b_observation_page) {
        uint32_t *word = (uint32_t *)(sx7b_observation_page + ARM_IRQS) + irq;

        qatomic_set(word, cpu_to_le32(le32_to_cpu(qatomic_read(word)) + 1u));
    }
}

#endif
