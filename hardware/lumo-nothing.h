/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The addresses of the board's bus where neither memory nor registers are.
 *
 * QEMU ignores such an access without a word, because the machines set
 * ignore_memory_transaction_failures. This region lies below everything else
 * in the board's map, answers with zero as before, and enters the access
 * with the program's address into the ledger (lumo-ledger.h).
 *
 * What an M60-D1 does there is not measured. Its kernel has handlers for
 * external aborts, so expect a crash of the program or the board.
 *
 * Accesses arrive without QEMU's global lock, from a processor's thread, or
 * from a controller's DMA, which then has no program address. */
#ifndef LUMO_NOTHING_H
#define LUMO_NOTHING_H

#include "hw/misc/lumo-ledger.h"
#include "hw/misc/lumo-pman-bus.h"

typedef struct {
    MemoryRegion io;
    const PmanMaster *master;       /* names the processor and finds its program address */
} SX7Nothing;

static void nothing_note(const SX7Nothing *n, uint32_t address, bool write)
{
    ledger_nothing(current_cpu ? n->master->group : LEDGER_DEVICE, address, write, pman_master_pc(n->master));
}

static MemTxResult nothing_read(void *opaque, hwaddr address, uint64_t *data, unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    if (!attrs.debug) {
        nothing_note(opaque, address, false);
    }
    return MEMTX_OK;
}

static MemTxResult nothing_write(void *opaque, hwaddr address, uint64_t data, unsigned size, MemTxAttrs attrs)
{
    if (!attrs.debug) {
        nothing_note(opaque, address, true);
    }
    return MEMTX_OK;
}

static const MemoryRegionOps nothing_ops = {
    .read_with_attrs = nothing_read,
    .write_with_attrs = nothing_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void nothing_init(SX7Nothing *n, Object *owner, const PmanMaster *master)
{
    n->master = master;
    memory_region_init_io(&n->io, owner, &nothing_ops, n, "sx7.nothing", 4ull * GiB);
    memory_region_enable_lockless_io(&n->io);
    memory_region_add_subregion_overlap(get_system_memory(), 0, &n->io, -10);
}

#endif
