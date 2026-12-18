/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7B comparison eMMC. Keep a full legacy reliable write together until
 * its final sector arrives. The card is disposable and has no live migration. */
#ifndef LUMO_PAGE_H
#define LUMO_PAGE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define LUMO_REL_SECTORS 8u
#define LUMO_SECTOR_SIZE 512u
#define LUMO_PAGE_SIZE (LUMO_REL_SECTORS * LUMO_SECTOR_SIZE)

typedef struct {
    uint64_t base;
    unsigned sectors;
    bool armed;
    uint8_t bytes[LUMO_PAGE_SIZE];
} LumoPage;

typedef enum {
    LUMO_PAGE_ERROR,
    LUMO_PAGE_MORE,
    LUMO_PAGE_READY,
} LumoPageResult;

static inline void lumo_page_cancel(LumoPage *page)
{
    page->armed = false;
    page->sectors = 0;
}

/* Only regular user-area CMD23 requests. Single-sector reliable writes
 * and ordinary multi-block transfers keep the original single-block path. */
static inline void lumo_page_count(LumoPage *page, uint32_t arg, unsigned partition)
{
    lumo_page_cancel(page);
    page->armed = partition == 0 && (arg & 0x8000ffffu) == (0x80000000u | LUMO_REL_SECTORS);
}

static inline LumoPageResult lumo_page_stage(LumoPage *page, uint64_t addr, uint64_t capacity,
                                              const uint8_t *data, uint32_t length, uint32_t remaining)
{
    if (!page->sectors) {
        page->base = addr;
    }
    if (!page->armed || page->sectors >= LUMO_REL_SECTORS || length != LUMO_SECTOR_SIZE ||
        remaining != LUMO_REL_SECTORS - page->sectors || page->base % LUMO_PAGE_SIZE ||
        capacity < LUMO_PAGE_SIZE || page->base > capacity - LUMO_PAGE_SIZE ||
        addr != page->base + page->sectors * LUMO_SECTOR_SIZE) {
        lumo_page_cancel(page);
        return LUMO_PAGE_ERROR;
    }
    memcpy(page->bytes + page->sectors * LUMO_SECTOR_SIZE, data, LUMO_SECTOR_SIZE);
    if (++page->sectors < LUMO_REL_SECTORS) {
        return LUMO_PAGE_MORE;
    }
    lumo_page_cancel(page);
    return LUMO_PAGE_READY;
}

#endif
