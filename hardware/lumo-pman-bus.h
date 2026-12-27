/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The memory guard as a bus master of QEMU meets it.
 *
 * A PmanMaster is one security group's view of RAM. Memory that the group
 * may read and write stays ordinary RAM and costs nothing. Over every other
 * stretch lies a cut, an I/O region that asks lumo-pman.h about each access.
 * pman_master_sync lays the cuts again after a change of a region table.
 *
 * Its container is the memory of the ARM cores (one for each security
 * state), of the USB and SD controllers or of a MIPS core. The map of the
 * board below it does not change.
 *
 * The guard also sees what a cache does. A cached write to a line that is not
 * in the cache first reads the whole line. Where a group may only write, that
 * read is stopped although the program never asked for one. The page walk
 * (sx7-memory.patch) marks such accesses with MEMORY_CACHED. The write itself
 * still arrives, as it does when the cache writes the line back. QEMU has no
 * cache, so this takes each new line of a core for a miss. MIPS accesses
 * carry no mark.
 *
 * Cuts run without QEMU's global lock on the thread of the access. Setup and
 * pman_master_sync need that lock. */
#ifndef LUMO_PMAN_BUS_H
#define LUMO_PMAN_BUS_H

#include "accel/tcg/cpu-loop.h"
#include "hw/core/cpu.h"
#include "hw/misc/lumo-memory-types.h"
#include "hw/misc/lumo-pman.h"
#include "qemu/error-report.h"
#include "system/address-spaces.h"
#include "system/memory.h"

#define PMAN_CUTS   16u
#define PMAN_LINE   32u     /* bytes in a line of the Cortex-A9 */

/* Where a stretch of RAM appears on the bus of a master. */
typedef struct {
    uint32_t bus, physical;
    uint64_t bytes, ram; /* ram is the offset in the RAM file */
} PmanWindow;

typedef struct PmanMaster PmanMaster;

typedef struct {
    MemoryRegion io;
    PmanMaster *master;
    uint32_t bus, physical, allowed; /* the same rights in the whole stretch */
    uint64_t bytes;
    uint8_t *host;
} PmanCut;

struct PmanMaster {
    MemoryRegion root, system; /* unused if the cuts lie in the board's own map */
    const PmanWindow *windows;
    unsigned group, count, used;
    uint32_t generation;
    uint32_t (*pc)(const uint64_t *at); /* of the running program, NULL for a controller */
    uint8_t *ram;
    uint32_t line[8];      /* the last line that each core filled, plus one */
    bool full;
    PmanCut cut[PMAN_CUTS];
};

static uint32_t pman_clock_ms(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / SCALE_MS;
}

/* The guest's instruction behind the present access, 0 for a controller. */
static uint32_t pman_master_pc(const PmanMaster *m)
{
    uint64_t at[8] = {0}; /* what QEMU keeps for each instruction, INSN_START_WORDS at most */
    if (!m->pc || !current_cpu || !cpu_unwind_state_data(current_cpu, current_cpu->mem_io_pc, at)) {
        return 0;
    }
    return m->pc(at);
}

static MemTxResult pman_cut_read(void *opaque, hwaddr offset, uint64_t *data, unsigned size, MemTxAttrs attrs)
{
    PmanCut *cut = opaque;
    PmanMaster *m = cut->master;
    *data = 0;
    if (attrs.debug || cut->allowed & PMAN_READ ||
        pman_pass_from(m->group, PMAN_READ, cut->physical + offset, size, 0, pman_master_pc(m))) {
        *data = ldn_le_p(cut->host + offset, size);
    }
    return MEMTX_OK;
}

static MemTxResult pman_cut_write(void *opaque, hwaddr offset, uint64_t data, unsigned size, MemTxAttrs attrs)
{
    PmanCut *cut = opaque;
    PmanMaster *m = cut->master;
    uint32_t address = cut->physical + offset;
    if (!attrs.debug) {
        if (!(cut->allowed & PMAN_WRITE) && !pman_pass_from(m->group, PMAN_WRITE, address, size, 0, pman_master_pc(m))) {
            return MEMTX_OK;
        }
        if (attrs.requester_id == MEMORY_CACHED && !(cut->allowed & PMAN_READ) && current_cpu) {
            uint32_t line = address & ~(PMAN_LINE - 1);
            uint32_t *last = &m->line[current_cpu->cpu_index % ARRAY_SIZE(m->line)];
            if (*last != line + 1) {
                *last = line + 1;
                pman_pass_from(m->group, PMAN_READ, line, PMAN_LINE, PMAN_FILL, pman_master_pc(m));
            }
        }
    }
    stn_le_p(cut->host + offset, size, data);
    return MEMTX_OK;
}

static const MemoryRegionOps pman_cut_ops = {
    .read_with_attrs = pman_cut_read,
    .write_with_attrs = pman_cut_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static uint32_t pman_access(const PmanMaster *m, uint32_t address)
{
    return pman_right(m->group, address).allowed & (PMAN_READ | PMAN_WRITE);
}

/* Follow the region tables. Cheap if nothing has changed. */
static void pman_master_sync(PmanMaster *m)
{
    uint32_t generation = pman_generation();
    struct { uint32_t bus, physical, allowed; uint64_t bytes, ram; } plan[PMAN_CUTS];
    unsigned n = 0;
    if (generation == m->generation) {
        return;
    }
    m->generation = generation;
    for (unsigned i = 0; i < m->count; i++) {
        const PmanWindow *w = &m->windows[i];
        uint64_t end = (uint64_t)w->physical + w->bytes;
        for (uint64_t at = w->physical, next; at < end; at = next) {
            uint32_t allowed = pman_access(m, at);
            next = MIN(pman_edge(at), end);
            while (next < end && pman_access(m, next) == allowed) {
                next = MIN(pman_edge(next), end);
            }
            if (allowed == (PMAN_READ | PMAN_WRITE)) {
                continue;
            }
            if (n == PMAN_CUTS) {
                if (!m->full) {
                    m->full = true;
                    warn_report("Memory guard: group %u has more forbidden stretches than the model holds", m->group);
                }
                break;
            }
            uint64_t skip = at - w->physical;
            plan[n].bus = w->bus + skip;
            plan[n].physical = at;
            plan[n].allowed = allowed;
            plan[n].bytes = next - at;
            plan[n++].ram = w->ram + skip;
        }
    }
    bool same = n == m->used;
    for (unsigned i = 0; same && i < n; i++) {
        same = plan[i].bus == m->cut[i].bus && plan[i].bytes == m->cut[i].bytes &&
               plan[i].allowed == m->cut[i].allowed;
    }
    if (same) {
        return;
    }
    memory_region_transaction_begin();
    for (unsigned i = 0; i < PMAN_CUTS; i++) {
        PmanCut *cut = &m->cut[i];
        memory_region_set_enabled(&cut->io, false);
        if (i < n) {
            cut->bus = plan[i].bus;
            cut->physical = plan[i].physical;
            cut->allowed = plan[i].allowed;
            cut->bytes = plan[i].bytes;
            cut->host = m->ram + plan[i].ram;
            memory_region_set_size(&cut->io, cut->bytes);
            memory_region_set_address(&cut->io, cut->bus);
            memory_region_set_enabled(&cut->io, true);
        }
    }
    m->used = n;
    memory_region_transaction_commit();
}

/* windows must outlive the machine. With `shared` the cuts go into the
 * board's own map, for a process with a single master. Otherwise the
 * master's memory is m->root. */
static void pman_master_init(PmanMaster *m, Object *owner, unsigned group, const PmanWindow *windows,
                             unsigned count, uint8_t *ram, uint32_t (*pc)(const uint64_t *), bool shared)
{
    MemoryRegion *root = shared ? get_system_memory() : &m->root;
    m->group = group;
    m->windows = windows;
    m->count = count;
    m->ram = ram;
    m->pc = pc;
    m->generation = pman_generation() - 1;
    if (!shared) {
        memory_region_init(root, owner, "sx7.pman", UINT64_MAX);
        memory_region_init_alias(&m->system, owner, "sx7.pman.open", get_system_memory(), 0, UINT64_MAX);
        memory_region_add_subregion(root, 0, &m->system);
    }
    for (unsigned i = 0; i < PMAN_CUTS; i++) {
        PmanCut *cut = &m->cut[i];
        cut->master = m;
        memory_region_init_io(&cut->io, owner, &pman_cut_ops, cut, "sx7.pman.cut", 4096);
        memory_region_enable_lockless_io(&cut->io);
        memory_region_set_enabled(&cut->io, false);
        memory_region_add_subregion_overlap(root, 0, &cut->io, 1);
    }
    pman_master_sync(m);
}

#endif
