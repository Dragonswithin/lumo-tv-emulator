/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The time that the ARM cores spend on memory outside their caches.
 *
 * The display layer, the buffers of the media processors and those of the
 * GPU are mapped without a cache. There the M60-D1 is slower than RAM speed
 * by more than a factor of ten, which decides whether software meets a
 * refresh. Without this model a guest finds a plain store the fastest way to
 * draw, while the TV finds a write call faster.
 *
 * QEMU calls uncached_access through sx7-memory.patch for each load and
 * store to such a page. The core collects the price and then waits for it,
 * at least UNCACHED_WAIT at a time, and longer if the other cores took the
 * bus meanwhile. Prices are TV time, so a slowed clock makes the wait longer.
 *
 * Measured on an M60-D1 in December 2026, one core at work:
 *  - Own mapping of the display layer, strongly ordered: 127 to 148 ns for
 *    8 bytes, the same for STRD, STM and 128-byte VSTM.
 *  - A write call to the same layer, for which the driver has a mapping as
 *    device memory: 25 to 30 ns for 8 bytes, including the read of the source.
 *  - Video input written as 4-byte words: 166 ms for 3.3 MB, 200 ns for each
 *    word with everything around it. So a lone word costs a whole beat.
 *  - Reading a page of the display layer: 78 to 97 ms, 75 to 93 ns for
 *    8 bytes. Reading back a GPU picture: 102 to 105 ms, 98 to 101 ns.
 *
 *  - All four cores together: 64 ns for 8 bytes in their own mapping, 29 ns
 *    in write calls. So they share a bus, which device memory fills with a
 *    single core.
 *
 * Assumed: that these prices follow from the memory type alone, and so hold
 * for all RAM, and that buffered memory takes stores as device memory does.
 * Cached memory, the speed of the cores and what the other processors take
 * from the bus are not modelled. */
#ifndef LUMO_UNCACHED_H
#define LUMO_UNCACHED_H

#include <stdbool.h>
#include <stdint.h>

#include "lumo-core-speed.h"
#include "lumo-memory-types.h"
#include "lumo-readback.h"

/* Nanoseconds for each beat of up to 8 bytes. */
#define UNCACHED_ORDERED_STORE  140u
#define UNCACHED_DEVICE_STORE   22u
#define UNCACHED_BUFFERED_STORE 22u
#define UNCACHED_LOAD           90u
#define UNCACHED_SHARED         64u  /* of a strongly ordered beat, on the bus */
#define UNCACHED_WAIT           1500 /* host ns, large beside a look at the clock */

/* What the way through QEMU takes on the host, so not waited for again. */
#define UNCACHED_OWN_RAM 12u
#define UNCACHED_OWN_CUT 60u /* through a cut of lumo-pman-bus.h */

/* Host-only totals in sx7video: four cores with loads and stores for three
 * types, each {accesses, bytes, ns}. Only the core writes its own. */
#define UNCACHED_PAGE  0x91000u
#define UNCACHED_CORES 4u
enum { UNCACHED_ACCESSES, UNCACHED_BYTES, UNCACHED_NS, UNCACHED_WORDS };

typedef struct {
    int64_t owed;       /* host ns, negative after a wait that took too long */
    int64_t bus;        /* host ns on the bus since the last settlement */
    int64_t since;      /* host time of that */
    uint64_t next;      /* address behind the last word store */
    uintptr_t place;    /* and the generated code that made it */
} UncachedCore;

/* The price in TV ns of an access of up to 16 bytes. Some instructions store
 * several registers, which QEMU does word by word. The second word of such
 * a pair shares the beat of the first. A loop comes from one place in the
 * generated code, so its words are not taken for pairs. */
static inline unsigned uncached_price(UncachedCore *core, unsigned type, bool store, uint64_t address,
                                      unsigned size, uintptr_t place)
{
    unsigned beats = ((address & 7) + size + 7) >> 3;
    unsigned beat = !store ? UNCACHED_LOAD :
                    type == MEMORY_ORDERED ? UNCACHED_ORDERED_STORE :
                    type == MEMORY_DEVICE ? UNCACHED_DEVICE_STORE : UNCACHED_BUFFERED_STORE;
    if (size == 4) {
        bool paired = address & 4 && address == core->next && place != core->place;
        core->next = address + 4;
        core->place = place;
        if (paired) {
            return 0;
        }
    } else {
        core->next = 0;
    }
    /* Buffered stores merge, whatever their size. */
    return store && type == MEMORY_BUFFERED ? (beat * size + 7) >> 3 : beats * beat;
}

/* How long that access keeps the bus from the other cores. */
static inline unsigned uncached_share(unsigned type, unsigned price)
{
    return type == MEMORY_ORDERED ? price * UNCACHED_SHARED / UNCACHED_ORDERED_STORE : price;
}

#ifdef QEMU_OSDEP_H
static unsigned uncached_divisor;
static uint64_t *uncached_page;
static int64_t uncached_bus; /* host time until which the bus is taken */

static void uncached_access(CPUState *cpu, uint64_t physical, unsigned type, bool store,
                            vaddr address, unsigned size, bool io, uintptr_t place)
{
    static __thread UncachedCore core;
    if (physical >= 0xf0000000u || type < MEMORY_BUFFERED || type > MEMORY_ORDERED) {
        return;
    }
    unsigned price = uncached_price(&core, type, store, address, size, place);
    uint64_t *total = uncached_page + UNCACHED_WORDS *
                      (6 * (cpu->cpu_index % UNCACHED_CORES) + 2 * (type - MEMORY_BUFFERED) + store);
    qatomic_set(&total[UNCACHED_ACCESSES], total[UNCACHED_ACCESSES] + 1);
    qatomic_set(&total[UNCACHED_BYTES], total[UNCACHED_BYTES] + size);
    qatomic_set(&total[UNCACHED_NS], total[UNCACHED_NS] + price);
    core.owed += (int64_t)price * uncached_divisor - (io ? UNCACHED_OWN_CUT : UNCACHED_OWN_RAM);
    core.bus += (int64_t)uncached_share(type, price) * uncached_divisor;
    if (core.owed >= UNCACHED_WAIT || core.bus >= UNCACHED_WAIT) {
        int64_t start = get_clock(), now = start, free = qatomic_read(&uncached_bus), seen, until;
        do {
            seen = free;
            until = MAX(seen, core.since) + core.bus;
            free = qatomic_cmpxchg(&uncached_bus, seen, until);
        } while (free != seen);
        until = MAX(until, start + core.owed);
        while (now < until) {
            now = get_clock();
        }
        core.owed = until - now;
        core.bus = 0;
        core.since = now;
        core_speed_waited(now - start);
    } else if (core.owed < -UNCACHED_WAIT) {
        core.owed = -UNCACHED_WAIT;
    }
}

static Readback *uncached_pictures;

static void uncached_profile(CPUState *cpu, uint64_t physical, unsigned type, bool store,
                             vaddr address, unsigned size, bool io, uintptr_t place)
{
    static __thread ReadbackLookup cache;
    if (!store && type >= MEMORY_BUFFERED && type <= MEMORY_ORDERED) {
        readback_load(uncached_pictures, &cache, cpu->cpu_index, cpu->neg.readback_load, physical, size);
    }
    uncached_access(cpu, physical, type, store, address, size, io, place);
}

/* video is the start of the sx7video page. */
static void uncached_init(uint8_t *video)
{
    uncached_page = (uint64_t *)(video + UNCACHED_PAGE);
    uncached_divisor = sx7a_clock_divisor();
    uncached_pictures = readback_attach(video);
    cpu_profiles_readback = uncached_pictures != NULL;
    tlb_uncached_access = cpu_profiles_readback ? uncached_profile : uncached_access;
}
#endif

#endif
