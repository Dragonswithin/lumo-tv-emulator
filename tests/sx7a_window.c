/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks hardware/lumo-window.h with the address arithmetic of the media
 * firmware: WINDOW_VIEW for RAM behind the registers and the fixed virtual
 * windows. Synthetic addresses only: no QEMU, no guest files. The memory
 * map itself is lumo-media.c's use of the same constants, which the
 * generated guest in demo/sx7a_boot_media.S exercises. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

static uint32_t view;

static void sx7_put(uint8_t *registers, uint32_t reg, unsigned size, uint32_t value)
{
    assert(!registers && reg == 0x100140f8 && size == 4);
    view = value;
}

#include "../hardware/lumo-window.h"

/* A bus address as the core must use it: moved up only if that lands in
 * bits 31:30 = 01. */
static uint32_t core_address(uint32_t bus)
{
    uint32_t moved = bus + (view & 3) * 0x10000000u;
    return moved >> 30 == 1 ? moved : bus;
}

/* The reverse, applied before an address goes to other hardware. */
static uint32_t bus_address(uint32_t core)
{
    return core - (core >> 30 == 1) * (view & 3) * 0x10000000u;
}

/* The byte in the RAM file behind a core address, or -1 for register space. */
static int64_t ram_offset(uint32_t core)
{
    if (core < WINDOW_LOWER_BYTES) {
        return core;
    }
    if (core - WINDOW_BANK < WINDOW_BANK_BYTES) {
        return (int64_t)core - WINDOW_BANK + WINDOW_BANK_RAM;
    }
    return core - WINDOW_UPPER < WINDOW_UPPER_BYTES ?
           (int64_t)core - WINDOW_UPPER + WINDOW_LOWER_BYTES : -1;
}

/* What the processor makes of a virtual address below 0x80000000. The
 * access mode in bits 6:4 has to be zero, untranslated. */
static uint32_t window(uint32_t address)
{
    uint32_t segment = (uint16_t)(WINDOW_SEGMENTS >> (address >> 30 ? 0 : 16));
    assert(!(segment & 0x1f8));
    return segment >> 9 << 29 | (address & 0x3fffffff);
}

int main(void)
{
    /* Unset, a record above 256 MiB would go to register space. */
    assert(ram_offset(core_address(0x12345800)) == -1);
    window_reset(NULL);
    for (uint64_t bus = 0; bus < 0x50000000u; bus += 0x7ff800) {
        uint32_t core = core_address((uint32_t)bus);
        assert(ram_offset(core) == (int64_t)bus && bus_address(core) == bus);
        /* The display firmware's fixed form of the same step. Both cores
         * use the virtual window at zero for the result. */
        if (bus >= WINDOW_LOWER_BYTES) {
            assert(core - WINDOW_UPPER == bus - 0x10000000u);
            assert(window(core - WINDOW_UPPER) == core);
        }
    }
    /* The second bank keeps its address on every bus. The RAM file has no
     * gap where the ARM cores see one between the banks. */
    for (uint64_t bus = 0x80000000u; bus < 0xc0000000u; bus += 0x7ff800) {
        uint32_t core = core_address((uint32_t)bus);
        assert(core == bus && bus_address(core) == bus && window(core - 0x40000000u) == core);
        assert(ram_offset(core) == (int64_t)bus - 0x20000000);
    }
    assert(core_address(0x0fffffff) == 0x0fffffff && core_address(0x10000000) == 0x40000000);
    return 0;
}
