/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7 register storage shared only between the three isolated CPU models.
 * LUMO_SX7B_BOARD builds answer the read-only SoC model word here for both
 * CPUs (lumo-model.h). */
#ifndef LUMO_SX7_BUS_H
#define LUMO_SX7_BUS_H

#include "qemu/atomic.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qemu/error-report.h"
#include "system/hostmem.h"
#ifdef LUMO_SX7B_BOARD
#include "hw/misc/lumo-model.h"
#endif

#define SX7_IO_BYTES (256 * MiB)

#ifdef LUMO_SX7A_488
#include "lumo-clock.h"
#else
/* Legacy clocks use the same integer period as the original models. */
static inline int64_t sx7_next_frame(int64_t now)
{
    const int64_t duration = NANOSECONDS_PER_SECOND / 60;
    return now - now % duration + duration;
}
#endif

static inline void *sx7_backend(const char *path, uint64_t bytes)
{
    Object *obj = object_resolve_path(path, NULL);
    MemoryRegion *mr;

    if (!obj || !object_dynamic_cast(obj, TYPE_MEMORY_BACKEND)) {
        error_report("Missing SX7 interconnect");
        exit(1);
    }
    mr = host_memory_backend_get_memory(MEMORY_BACKEND(obj));
    if (memory_region_size(mr) != bytes) {
        error_report("Unexpected SX7 interconnect size");
        exit(1);
    }
    host_memory_backend_set_mapped(MEMORY_BACKEND(obj), true);
    return memory_region_get_ram_ptr(mr);
}

static inline uint8_t *sx7_registers(void)
{
    return sx7_backend("/objects/sx7io", SX7_IO_BYTES);
}

/* ARM 0xf....... and MIPS 0x1....... name the same little-endian cells.
 * QEMU breaks unaligned accesses into naturally aligned power-of-two pieces. */
static inline uint32_t sx7_get(uint8_t *bus, uint32_t reg, unsigned size)
{
#ifdef LUMO_SX7B_BOARD
    if (sx7b_model_register(reg)) {
        return sx7b_model_read(reg, size);
    }
#endif
    uint32_t offset = reg & (SX7_IO_BYTES - 1);
    uint8_t *p = bus + offset;
    /* These twelve semaphores are initialized and released with a one.
     * A successful read claims the cell for a single bus master. */
    if (size == 4 && offset >= 0x05024070 && offset < 0x050240a0) {
        return le32_to_cpu(qatomic_xchg((uint32_t *)p, 0));
    }
    switch (size) {
    case 1:
        return qatomic_read(p);
    case 2:
        return le16_to_cpu(qatomic_read((uint16_t *)p));
    case 4:
        return le32_to_cpu(qatomic_read((uint32_t *)p));
    default:
        g_assert_not_reached();
    }
}

static inline void sx7_put(uint8_t *bus, uint32_t reg, unsigned size, uint32_t value)
{
#ifdef LUMO_SX7B_BOARD
    if (sx7b_model_register(reg)) {
        return;
    }
#endif
    uint8_t *p = bus + (reg & (SX7_IO_BYTES - 1));
    if (size == 4 && (reg & 0x0fffffff) >= 0x05024070 && (reg & 0x0fffffff) < 0x050240a0) {
        qatomic_store_release((uint32_t *)p, cpu_to_le32(value));
        return;
    }
    switch (size) {
    case 1:
        qatomic_set(p, value);
        break;
    case 2:
        qatomic_set((uint16_t *)p, cpu_to_le16(value));
        break;
    case 4:
        qatomic_set((uint32_t *)p, cpu_to_le32(value));
        break;
    default:
        g_assert_not_reached();
    }
}

/* One panel, observed from both the ARM mixer and the display processor. */
#define PANEL_ENABLE 0x19a00130u
#define PANEL_CONTROL 0x19a00134u
#define PANEL_STATUS 0x19a00358u
#define PANEL_TIMING 0x19a00808u

static inline uint32_t sx7_panel_flags(uint8_t *registers)
{
    uint32_t mode = sx7_get(registers, PANEL_CONTROL, 4);
    uint32_t enabled = sx7_get(registers, PANEL_ENABLE, 4);
    uint32_t timing = sx7_get(registers, PANEL_TIMING, 4);
    uint32_t flags = (mode & 1 ? enabled >> 16 : 0) | (mode & 2 ? enabled >> 24 : 0);
    flags &= 0x29;
    if (!flags || !(timing >> 16) || !(timing & 0xffff)) {
        return 0;
    }
    return flags;
}

#endif
