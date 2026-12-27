/* SPDX-License-Identifier: GPL-2.0-or-later */
/* How a page of the Cortex-A9 cores is mapped, for the parts of the model
 * where that matters. QEMU itself has no cache and forgets the type.
 *
 * sx7-memory.patch reads it from each short page table entry and leaves
 * it in the requester_id of the page's bus attributes, which nothing else
 * in this machine uses. lumo-pman-bus.h needs it for the line that a cached
 * write reads first, lumo-uncached.h for the time that uncached memory takes.
 * Accesses without a page table keep MEMORY_UNTYPED. */
#ifndef LUMO_MEMORY_TYPES_H
#define LUMO_MEMORY_TYPES_H

enum {
    MEMORY_UNTYPED = 0,
    MEMORY_CACHED = 0x5341, /* write-back in the data cache */
    MEMORY_BUFFERED,        /* normal memory outside the data cache */
    MEMORY_DEVICE,          /* device memory: a store need not wait for its end */
    MEMORY_ORDERED,         /* strongly ordered: each access waits for its end */
};

#endif
