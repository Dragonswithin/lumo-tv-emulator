/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Where the two MIPS media cores find guest RAM.
 *
 * Their bus addresses 0x10000000-0x1fffffff hold registers, so only the
 * first 256 MiB of RAM appears at its own address. The next GiB appears
 * from WINDOW_UPPER. The second RAM bank keeps the address that the ARM
 * cores use, WINDOW_BANK. hardware/lumo-media.c maps the three ranges.
 *
 * KSEG0 and KSEG1 reach the first 512 MiB of the bus. For the rest, a
 * virtual address is 0x40000000 lower than its bus address, without a TLB
 * entry. Both stock firmwares subtract that for every address up to
 * 0xbfffffff and report a higher one as invalid. A TLB miss ends in an
 * endless loop there. WINDOW_SEGMENTS states the rule as the two 1 GiB
 * segments of CP0 SegCtl2, kernel only and uncached. How the real core
 * implements it is unknown.
 *
 * WINDOW_VIEW bits 1:0 give the distance between a RAM address and its
 * place in the upper range, in steps of 256 MiB. The stock AV firmware
 * adds it to every frame address before touching the frame's trailing
 * information record, and subtracts it before programming other hardware.
 * With zero there, those records land in register space without an error
 * and the display firmware never sees a decoded picture as a signal.
 *
 * The value 3 follows from the map: the stock display firmware has the
 * same distance built in as a constant. No stock ARM code is known to
 * write the register, so the model presents it at reset. Whether the
 * hardware resets to 3 or its first loader stores it is unknown, and
 * other values do not move the ranges here. */
#ifndef LUMO_WINDOW_H
#define LUMO_WINDOW_H

#include <stdint.h>

#define WINDOW_LOWER_BYTES 0x10000000u
#define WINDOW_UPPER       0x40000000u
#define WINDOW_UPPER_BYTES 0x40000000u
#define WINDOW_BANK        0x80000000u
#define WINDOW_BANK_BYTES  0x40000000u
#define WINDOW_BANK_RAM    0x60000000u  /* the bank's place in the RAM file */
#define WINDOW_VIEW        0x100140f8u

/* One segment: bus address bits 31:29 in bits 15:9, coherency 2. */
#define WINDOW_SEGMENT(bus) ((bus) >> 29 << 9 | 2u)
/* The upper half covers virtual addresses from zero, the lower half those
 * from 0x40000000. */
#define WINDOW_SEGMENTS (WINDOW_SEGMENT(WINDOW_UPPER) << 16 | WINDOW_SEGMENT(WINDOW_BANK))

static inline void window_reset(uint8_t *registers)
{
    sx7_put(registers, WINDOW_VIEW, 4, (WINDOW_UPPER - WINDOW_LOWER_BYTES) >> 28);
}

#endif
