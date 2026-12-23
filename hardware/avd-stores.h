/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Frame stores of one stream in the stream decoder model
 * (hardware/avd-engine.c): which are free, and whose frame each one holds.
 *
 * The firmware attaches a memory region. stores_attach() divides it into
 * equal stores for the present picture size (hardware/avd-frames.h). A
 * picture takes a store in coding order. The store goes to the firmware with
 * its frame in display order and is free again when the firmware releases
 * it.
 *
 * With a new picture size the firmware attaches memory again, usually the
 * same region, while it still shows frames of the old size. Those frames
 * keep their bytes, so no store is taken that reaches into one of them. The
 * firmware releases a frame by number and luma address. The address tells a
 * frame of an earlier layout from the one that has its number now.
 *
 * Addresses are the firmware's own. The caller has checked the region and
 * accesses the pixels. */
#ifndef AVD_STORES_H
#define AVD_STORES_H

#include "avd-frames.h"
#include <stdbool.h>
#include <stdint.h>

#define STORES 64u
#define STORES_OLD (2 * STORES)
/* A frame that comes out proves that a picture coded this long before it
 * was damaged and never will. */
#define STORES_PATIENCE 32u

struct store {
    enum { FREE, DECODED, SHOWN } state;
    uint64_t number, time; /* of its picture: place in coding order, time stamp */
};

struct stores {
    struct avd_layout layout;
    uint32_t base;
    unsigned count, old;
    struct store at[STORES];
    struct old_frame { uint32_t store, luma, bytes; } kept[STORES_OLD];
};

static inline uint32_t stores_luma(const struct stores *t, unsigned store)
{
    return t->base + store * t->layout.bytes;
}

static inline void stores_attach(struct stores *t, const struct avd_layout *layout, uint32_t base, uint32_t size)
{
    for (unsigned i = 0; i < t->count; i++) {
        if (t->at[i].state == SHOWN && t->old < STORES_OLD) {
            t->kept[t->old++] = (struct old_frame){i, stores_luma(t, i), t->layout.bytes};
        }
        t->at[i].state = FREE;
    }
    uint32_t count = size / layout->bytes;
    t->layout = *layout;
    t->base = base;
    t->count = count < STORES ? count : STORES;
}

static inline bool stores_blocked(const struct stores *t, unsigned store)
{
    uint32_t luma = stores_luma(t, store);
    for (unsigned i = 0; i < t->old; i++) {
        if (luma < t->kept[i].luma + t->kept[i].bytes && t->kept[i].luma < luma + t->layout.bytes) {
            return true;
        }
    }
    return false;
}

/* Take a store for a picture. Returns STORES when none is free. */
static inline unsigned stores_take(struct stores *t, uint64_t number)
{
    for (unsigned i = 0; i < t->count; i++) {
        if (t->at[i].state == FREE && !stores_blocked(t, i)) {
            t->at[i] = (struct store){DECODED, number, 0};
            return i;
        }
    }
    return STORES;
}

/* Hand the store with this picture to the firmware. Returns STORES when the
 * picture has none, because it was passed over or forgotten. */
static inline unsigned stores_show(struct stores *t, uint64_t number)
{
    unsigned found = STORES;
    for (unsigned i = 0; i < t->count; i++) {
        if (t->at[i].state == DECODED && t->at[i].number == number) {
            t->at[i].state = SHOWN;
            found = i;
        } else if (t->at[i].state == DECODED && t->at[i].number + STORES_PATIENCE < number) {
            t->at[i].state = FREE;
        }
    }
    return found;
}

static inline void stores_release(struct stores *t, uint32_t store, uint32_t luma)
{
    for (unsigned i = 0; i < t->old; i++) {
        if (t->kept[i].store == store && t->kept[i].luma == luma) {
            t->kept[i] = t->kept[--t->old];
            return;
        }
    }
    if (store < t->count && t->at[store].state == SHOWN && stores_luma(t, store) == luma) {
        t->at[store].state = FREE;
    }
}

/* Forget the pictures whose frames have not come out. */
static inline void stores_cancel(struct stores *t)
{
    for (unsigned i = 0; i < t->count; i++) {
        if (t->at[i].state == DECODED) {
            t->at[i].state = FREE;
        }
    }
}

#endif
