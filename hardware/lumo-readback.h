/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional, host-only H.264 picture read counters in sx7video. A single
 * decoder publishes each physical Y + CbCr range before FRAME_READY and
 * retires it on RELEASE_STORE. Never include the trailing firmware record.
 * Preserve held pictures across reconfiguration and history wrap. */
#ifndef LUMO_READBACK_H
#define LUMO_READBACK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define READBACK_PAGE 0xa1000u
#define READBACK_MAGIC 0x52425031u
#define READBACK_COUNT 1023u
#define READBACK_CORES 4u
#define READBACK_TYPES 5u /* scalar, LDM32, vector32, vector64, other multiple */

typedef struct {
    uint32_t serial, live, stream, physical, length, store, pitch, rows;
    uint64_t bytes[READBACK_CORES][READBACK_TYPES];
} ReadbackPicture;

typedef struct {
    uint32_t magic, serial, cursor, overwritten, dropped, reserved[43];
    ReadbackPicture frames[READBACK_COUNT];
} Readback;

_Static_assert(sizeof(ReadbackPicture) == 192 && sizeof(Readback) == 192 * 1024, "sim/readback.py layout");

static inline Readback *readback_attach(uint8_t *video)
{
    Readback *r = (Readback *)(video + READBACK_PAGE);
    return r->magic == READBACK_MAGIC ? r : NULL;
}

static inline void readback_release(Readback *r, unsigned stream, uint32_t store, uint32_t physical)
{
    if (!r) {
        return;
    }
    for (unsigned i = 0; i < READBACK_COUNT; ++i) {
        ReadbackPicture *p = r->frames + i;
        if (p->stream == stream && (store == UINT32_MAX || (p->store == store && p->physical == physical))) {
            __atomic_store_n(&p->live, 0, __ATOMIC_RELEASE);
        }
    }
}

static inline void readback_show(Readback *r, unsigned stream, uint32_t store, uint32_t physical,
                                 uint32_t pitch, uint32_t rows)
{
    if (!r) {
        return;
    }
    uint32_t serial = r->serial + 1;
    uint32_t length = pitch * rows * 3 / 2;
    for (unsigned i = 0; i < READBACK_COUNT; ++i) {
        ReadbackPicture *p = r->frames + i;
        if (p->live && p->physical < physical + length && physical < p->physical + p->length) {
            __atomic_store_n(&p->live, 0, __ATOMIC_RELEASE);
        }
    }
    for (unsigned i = 0; i < READBACK_COUNT; ++i) {
        ReadbackPicture *p = r->frames + r->cursor;
        r->cursor = (r->cursor + 1) % READBACK_COUNT;
        if (p->live) {
            continue;
        }
        if (__atomic_exchange_n(&p->serial, 0, __ATOMIC_ACQ_REL)) {
            ++r->overwritten;
        }
        p->stream = stream;
        p->physical = physical;
        p->length = length;
        p->store = store;
        p->pitch = pitch;
        p->rows = rows;
        for (unsigned c = 0; c < READBACK_CORES; ++c) {
            for (unsigned k = 0; k < READBACK_TYPES; ++k) {
                __atomic_store_n(&p->bytes[c][k], (uint64_t)serial << 32, __ATOMIC_RELAXED);
            }
        }
        __atomic_store_n(&p->serial, serial, __ATOMIC_RELEASE);
        __atomic_store_n(&p->live, serial, __ATOMIC_RELEASE);
        __atomic_store_n(&r->serial, serial, __ATOMIC_RELEASE);
        return;
    }
    ++r->dropped;
}

/* Remember a hit or a gap between pictures per CPU. Uncached accesses outside
 * decoded memory (including display writes) must not enter the byte totals.
 * A new publication invalidates even a cached miss. */
typedef struct {
    uint32_t generation, lo, hi;
    ReadbackPicture *hit;
} ReadbackLookup;

static inline void readback_load(Readback *r, ReadbackLookup *cache, unsigned core, unsigned kind,
                                 uint64_t address, unsigned size)
{
    uint32_t generation = __atomic_load_n(&r->serial, __ATOMIC_ACQUIRE);
    if (!generation || address >= 0xc0000000u || core >= READBACK_CORES || kind >= READBACK_TYPES) {
        return;
    }
    if (cache->generation != generation || address < cache->lo || address >= cache->hi) {
        cache->generation = generation;
        cache->lo = 0;
        cache->hi = 0xc0000000u;
        cache->hit = NULL;
        for (unsigned i = 0; i < READBACK_COUNT; ++i) {
            ReadbackPicture *p = r->frames + i;
            if (!__atomic_load_n(&p->live, __ATOMIC_ACQUIRE)) {
                continue;
            }
            uint32_t end = p->physical + p->length;
            if (address >= p->physical && address < end) {
                cache->lo = p->physical;
                cache->hi = end;
                cache->hit = p;
                break;
            }
            if (end <= address && end > cache->lo) {
                cache->lo = end;
            }
            if (p->physical > address && p->physical < cache->hi) {
                cache->hi = p->physical;
            }
        }
    }
    ReadbackPicture *p = cache->hit;
    if (!p && address + size > cache->hi) {
        readback_load(r, cache, core, kind, cache->hi, size - (cache->hi - address));
        return;
    }
    if (!p) {
        return;
    }
    uint32_t serial = __atomic_load_n(&p->live, __ATOMIC_ACQUIRE);
    uint32_t offset = address - p->physical;
    if (!serial || offset >= p->length) {
        return;
    }
    if (size > p->length - offset) {
        size = p->length - offset;
    }
    /* A stale load racing slot reuse cannot charge the new picture. Each
     * counter has a single CPU writer. Saturate instead of wrapping. */
    uint64_t *counter = &p->bytes[core][kind];
    uint64_t old = __atomic_load_n(counter, __ATOMIC_RELAXED);
    if (old >> 32 == serial) {
        uint32_t n = old;
        uint64_t next = (uint64_t)serial << 32 | (n > UINT32_MAX - size ? UINT32_MAX : n + size);
        __atomic_compare_exchange_n(counter, &old, next, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
}
#endif
