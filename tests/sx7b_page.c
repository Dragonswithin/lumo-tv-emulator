/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise each stop point in one reliable user-area eMMC transfer. */
#include <assert.h>
#include "../hardware/lumo-page.h"

#define REQUEST (0x80000000u | LUMO_REL_SECTORS)
#define CAPACITY (2 * LUMO_PAGE_SIZE)

static LumoPage page;
static uint8_t card[CAPACITY];
static uint8_t sector[LUMO_SECTOR_SIZE];

static void send_sector(unsigned i, uint8_t pattern)
{
    memset(sector, pattern + i, sizeof(sector));
    LumoPageResult result = lumo_page_stage(&page, LUMO_PAGE_SIZE + i * LUMO_SECTOR_SIZE,
                                             CAPACITY, sector, sizeof(sector), LUMO_REL_SECTORS - i);
    if (i + 1 < LUMO_REL_SECTORS) {
        assert(result == LUMO_PAGE_MORE && page.armed);
    } else {
        assert(result == LUMO_PAGE_READY && !page.armed && page.base == LUMO_PAGE_SIZE);
        memcpy(card + page.base, page.bytes, sizeof(page.bytes));
    }
}

static void interruption(unsigned stop)
{
    memset(card, 0xa5, sizeof(card));
    lumo_page_count(&page, REQUEST, 0);
    for (unsigned i = 0; i < stop; ++i) {
        send_sector(i, 0x10);
    }
    lumo_page_cancel(&page);
    assert(!page.armed && !page.sectors);
    for (unsigned i = 0; i < sizeof(card); ++i) {
        assert(card[i] == 0xa5);
    }
    lumo_page_count(&page, REQUEST, 0);
    for (unsigned i = 0; i < LUMO_REL_SECTORS; ++i) {
        send_sector(i, 0x20);
    }
    for (unsigned i = 0; i < LUMO_PAGE_SIZE; ++i) {
        assert(card[i] == 0xa5);
        assert(card[i + LUMO_PAGE_SIZE] == 0x20 + i / LUMO_SECTOR_SIZE);
    }
}

static void reject(uint64_t address, uint64_t size, uint32_t length, unsigned remaining)
{
    assert(lumo_page_stage(&page, address, size, sector, length, remaining) == LUMO_PAGE_ERROR);
    assert(!page.armed && !page.sectors);
}

int main(void)
{
    for (unsigned i = 0; i < LUMO_REL_SECTORS; ++i) {
        interruption(i);
    }
    for (unsigned i = 1; i <= 7; ++i) {
        lumo_page_count(&page, REQUEST, i);
        assert(!page.armed);
    }
    lumo_page_count(&page, LUMO_REL_SECTORS, 0);
    assert(!page.armed);
    lumo_page_count(&page, 0x80000001u, 0);
    assert(!page.armed);
    reject(0, CAPACITY, 512, 8);
    lumo_page_count(&page, REQUEST, 0);
    reject(512, CAPACITY, 512, 8);
    lumo_page_count(&page, REQUEST, 0);
    reject(LUMO_PAGE_SIZE, CAPACITY - 1, 512, 8);
    lumo_page_count(&page, REQUEST, 0);
    reject(0, 0, 512, 8);
    lumo_page_count(&page, REQUEST, 0);
    reject(UINT64_MAX - 4095, UINT64_MAX, 512, 8);
    lumo_page_count(&page, REQUEST, 0);
    reject(0, CAPACITY, 513, 8);
    lumo_page_count(&page, REQUEST, 0);
    send_sector(0, 0x30);
    reject(LUMO_PAGE_SIZE + 512, CAPACITY, 512, 8);
    lumo_page_count(&page, REQUEST, 0);
    send_sector(0, 0x40);
    reject(LUMO_PAGE_SIZE + 1024, CAPACITY, 512, 7);
    return 0;
}
