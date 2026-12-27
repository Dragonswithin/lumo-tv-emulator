/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks for the memory guard in hardware/lumo-pman.h and for the price of
 * uncached memory in hardware/lumo-uncached.h.
 *
 * The table is the one that a real M60-D1 reports in /proc/pman/secure. The
 * main case is the fault that this model exists for: the video input buffer
 * is write-only for the ARM, so a cached write, which first reads its line,
 * is stopped while an uncached one passes. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "../hardware/lumo-pman.h"
#include "../hardware/lumo-uncached.h"

static const uint32_t table[PMAN_HUBS][19][4] = {{
    {0x00000000, 0x0bbff000, 0x0007108c, 0x11101}, {0x0bc00000, 0x0cbff000, 0x00040014, 0x11101},
    {0x0cc00000, 0x0d7ff000, 0x08000e06, 0x11101}, {0x0d800000, 0x0dfff000, 0x00000222, 0x11101},
    {0x0e000000, 0x0e7ff000, 0x08000c06, 0x11101}, {0x0e000000, 0x0e7ff000, 0x00000008, 0x11001},
    {0x0e800000, 0x0e9ff000, 0x0000022e, 0x11101}, {0x0ea00000, 0x0ffff000, 0x00846c1e, 0x11101},
    {0x10000000, 0x101ff000, 0x0000600c, 0x11101}, {0x10200000, 0x10bff000, 0x00006004, 0x11101},
    {0x10c00000, 0x11dff000, 0x00006e26, 0x11101}, {0x10c00000, 0x11dff000, 0x00000008, 0x11001},
    {0x11e00000, 0x122ff000, 0x01400016, 0x11101}, {0x11e00000, 0x122ff000, 0x00000008, 0x11001},
    {0x12300000, 0x1f0ff000, 0x0178033e, 0x11101}, {0x1f100000, 0x256ff000, 0x2578019c, 0x11101},
    {0x25700000, 0x338ff000, 0x0080011c, 0x11101}, {0x33900000, 0x3ffff000, 0x0000010c, 0x11101},
    {0x40000000, 0x7ffff000, 0x00000000, 0x11101},
}, {
    {0x81600000, 0x8f5ff000, 0x0178033e, 0x11101}, {0x8f600000, 0x986ff000, 0x25f8019c, 0x11101},
    {0x98700000, 0xbffff000, 0x0007108c, 0x11101}, {0xc0000000, 0xfffff000, 0x00000000, 0x11101},
}, {
    {0x40000000, 0x472ff000, 0x2178008c, 0x11101}, {0x47300000, 0x5ffff000, 0x0007008c, 0x11101},
    {0x60000000, 0xfffff000, 0x00000000, 0x11101},
}};

static uint8_t *bus, *video;
static PmanMap map;

static uint32_t hub_get(unsigned hub, uint32_t offset)
{
    return pman_get(pman_base(hub) + offset);
}

static void hub_put(unsigned hub, uint32_t offset, uint32_t value)
{
    assert(pman_write(0xf0000000u + pman_base(hub) + offset, 4, value));
}

static bool may(unsigned group, uint32_t kind, uint32_t address)
{
    return !(kind & ~pman_right(group, address).allowed);
}

static void clear(void)
{
    for (unsigned hub = 0; hub < PMAN_HUBS; hub++) {
        hub_put(hub, PMAN_INT_CLEAR, ~0u);
    }
}

static void load(void)
{
    for (unsigned hub = 0; hub < PMAN_HUBS; hub++) {
        for (unsigned i = 0; i < 19; i++) {
            for (unsigned word = 0; word < 4; word++) {
                if (table[hub][i][3]) {
                    hub_put(hub, PMAN_TABLE + 0x20 * i + 4 * word, table[hub][i][word]);
                }
            }
        }
    }
}

static void rights(void)
{
    const uint32_t both = PMAN_READ | PMAN_WRITE;
    for (uint32_t at = 0x10c00000; at < 0x11e00000; at += 0xff000) {
        assert(may(PMAN_ARM, PMAN_WRITE, at) && !may(PMAN_ARM, PMAN_READ, at));
        assert(may(PMAN_ARM_SECURE, both, at) && may(PMAN_AV_CPU, both, at) && may(PMAN_DECODER, both, at));
        assert(!may(PMAN_DISPLAY_CPU, PMAN_READ, at) && !may(PMAN_GRAPHICS, PMAN_WRITE, at));
    }
    /* The last page of a region belongs to it, the next byte does not. */
    assert(may(PMAN_ARM, both, 0x0bbfffff) && !may(PMAN_ARM, PMAN_READ, 0x0bc00000));
    assert(!may(PMAN_DISPLAY_CPU, PMAN_READ, 0));           /* seen on the TV */
    assert(may(PMAN_GRAPHICS, both, 0x25700000) && may(PMAN_DISPLAY_CPU, both, 0x25700000));
    assert(may(PMAN_ARM, both, 0x40000000) && may(PMAN_USB, both, 0x47300000));
    assert(!may(PMAN_ARM, PMAN_READ, 0x60000000) && !may(PMAN_ARM, PMAN_READ, 0xc0000000));
    assert(may(PMAN_AV_CPU, both, 0x80000000));             /* no region covers the HEVC buffer */
    assert(pman_edge(0x10c00000) == 0x11e00000 && pman_edge(0xc0000000) == 1ull << 32);
    assert(pman_edge(0x80000000) == 0x81600000);
}

static void stopped(void)
{
    assert(pman_pass(PMAN_ARM, PMAN_WRITE, 0x10c00000, 0x1200000));
    assert(!hub_get(0, PMAN_INT_STATUS) && !pman_page[PMAN_COUNTS + PMAN_ARM]);
    /* An access counts from its first forbidden byte. */
    assert(!pman_pass_from(PMAN_ARM, PMAN_READ, 0x0bbffff0, 32, PMAN_FILL, 0x1234));
    assert(hub_get(0, PMAN_CMD) == 0x2003 && hub_get(0, PMAN_CMD_ADDR) == 0x0bc00000);
    assert(hub_get(0, PMAN_CMD_GROUP) == PMAN_ARM && hub_get(0, PMAN_CMD_REGION) == 2);
    assert(hub_get(0, PMAN_INT_STATUS) == 1u << PMAN_ARM && !pman_pending(0));
    /* The first access stays until the driver clears it. The status collects. */
    assert(!pman_pass(PMAN_DISPLAY_CPU, PMAN_WRITE, 0x100, 4));
    assert(hub_get(0, PMAN_CMD_ADDR) == 0x0bc00000);
    assert(hub_get(0, PMAN_INT_STATUS) == (1u << PMAN_ARM | 1u << PMAN_DISPLAY_CPU));

    /* As the stock driver does it: all groups but 19 and 20. */
    hub_put(0, PMAN_INT_ENABLE, 0xffe7ffff);
    assert(hub_get(0, PMAN_INT_ENABLED) == 0xffe7ffff && pman_pending(0) && !pman_pending(1));
    hub_put(0, PMAN_INT_CLEAR, 1u << PMAN_ARM);
    assert(pman_pending(0));
    hub_put(0, PMAN_INT_DISABLE, 1u << PMAN_DISPLAY_CPU);
    assert(!pman_pending(0) && hub_get(0, PMAN_INT_ENABLED) == 0xffe7ffef);
    hub_put(0, PMAN_INT_CLEAR, ~0u);
    assert(!pman_pass(19, PMAN_READ, 0x100, 4) && hub_get(0, PMAN_INT_STATUS) && !pman_pending(0));
    /* The driver cannot write what the hub reports. */
    hub_put(0, PMAN_CMD_ADDR, 5);
    hub_put(0, PMAN_INT_STATUS, 0);
    assert(hub_get(0, PMAN_CMD_ADDR) == 0x100 && hub_get(0, PMAN_INT_STATUS) == 1u << 19);
    clear();
    /* What the driver of a TV printed when its AV processor went astray. */
    assert(!pman_pass(PMAN_AV_CPU, PMAN_WRITE, 0x2ff0e0, 4) && hub_get(0, PMAN_CMD) == 0x2002);
    assert(hub_get(0, PMAN_CMD_ID) == 7 && hub_get(0, PMAN_CMD_ADDR) == 0x2ff0e0);
    assert(hub_get(0, PMAN_CMD_GROUP) == 1 && hub_get(0, PMAN_CMD_REGION) == 1 && hub_get(0, PMAN_INT_STATUS) == 2);
    clear();

    const uint32_t *row = pman_page + PMAN_FIRST_ROW;
    assert(pman_page[PMAN_USED] == 4 && !(pman_page[PMAN_SEQUENCE] & 1) && !pman_page[PMAN_LOST]);
    assert(row[PMAN_ROW_KEY] == (0x0bcu << 16 | PMAN_FILL | PMAN_KIND_READ << 8 | PMAN_ARM));
    assert(row[PMAN_ROW_PC] == 0x1234 && row[PMAN_ROW_COUNT] == 1);
    for (unsigned i = 0; i < 1000; i++) {
        assert(!pman_pass(PMAN_ARM, PMAN_READ, 0x0bc00000 + 4 * i, 4));
    }
    row += 4 * PMAN_ROW_WORDS;
    assert(pman_page[PMAN_USED] == 5 && row[PMAN_ROW_COUNT] == 1000);
    assert(row[PMAN_ROW_LOW] == 0x0bc00000 && row[PMAN_ROW_HIGH] == 0x0bc00f9c);
    for (unsigned i = 0; i < PMAN_ROWS; i++) {
        assert(!pman_pass(PMAN_USB, PMAN_WRITE, 0x12300000 + (i << 20), 4));
    }
    assert(pman_page[PMAN_USED] == PMAN_ROWS && pman_page[PMAN_LOST] == 5);
    assert(pman_page[PMAN_COUNTS + PMAN_USB] == PMAN_ROWS);
    clear();
}

/* The map answers as the table does, also inside a MiB with two answers. */
static void maps(void)
{
    static const unsigned groups[] = {PMAN_GRAPHICS, PMAN_ARM};
    for (unsigned g = 0; g < 2; g++) {
        memset(&map, 0, sizeof(map));
        pman_map_sync(&map, groups[g]);
        for (uint64_t at = 0; at >> 32 == 0; at += 0x7f000) {
            bool reads = may(groups[g], PMAN_READ, at), writes = may(groups[g], PMAN_WRITE, at);
            assert(pman_map_pass(&map, groups[g], PMAN_READ, at, 4096) == reads);
            assert(pman_map_pass(&map, groups[g], PMAN_WRITE, at, 4096) == writes);
            assert(reads || !(map.open[at >> 20] & 1));
        }
    }
    pman_map_sync(&map, PMAN_GRAPHICS);
    uint32_t generation = pman_generation();
    hub_put(0, PMAN_TABLE + 0x20 * 16 + 4, 0x25780000);   /* end the menu region within a MiB */
    assert(pman_generation() == generation + 1);
    hub_put(0, PMAN_TABLE + 0x20 * 16 + 4, 0x25780000);
    assert(pman_generation() == generation + 1);
    map.open[4095] = 0;
    pman_map_sync(&map, PMAN_GRAPHICS);
    assert(pman_map_pass(&map, PMAN_GRAPHICS, PMAN_WRITE, 0x25780ffc, 4));
    assert(pman_map_pass(&map, PMAN_GRAPHICS, PMAN_WRITE, 0x25781000, 4)); /* now outside all regions */
    hub_put(0, PMAN_TABLE + 0x20 * 16 + 8, 4);
    pman_map_sync(&map, PMAN_GRAPHICS);
    assert(!pman_map_pass(&map, PMAN_GRAPHICS, PMAN_WRITE, 0x25780ffc, 4));
    assert(pman_map_pass(&map, PMAN_GRAPHICS, PMAN_WRITE, 0x25781000, 4));
    clear();
}

static void registers(void)
{
    assert(!pman_write(0xf5006000, 4, 1) && !pman_write(0xf5004ffc, 4, 1));
    /* Narrow stores, as from the display processor's side of the bus. */
    assert(pman_write(0x15008100 + 0x3e0, 4, 0x11223344) && pman_write(0x15008100 + 0x3e1, 1, 0xaa));
    assert(pman_write(0x15008100 + 0x3e2, 2, 0xbbcc) && hub_get(1, 0x4e0) == 0xbbccaa44);
}

static void prices(void)
{
    UncachedCore core = {0};
    unsigned total = 0;
    /* 8 bytes cost the same as STRD and as STM, whose words come from two places. */
    assert(uncached_price(&core, MEMORY_ORDERED, true, 0x1000, 8, 1) == UNCACHED_ORDERED_STORE);
    total = uncached_price(&core, MEMORY_ORDERED, true, 0x1000, 4, 1);
    total += uncached_price(&core, MEMORY_ORDERED, true, 0x1004, 4, 2);
    assert(total == UNCACHED_ORDERED_STORE);
    /* A loop over words pays for each of them. */
    total = 0;
    for (unsigned i = 0; i < 100; i++) {
        total += uncached_price(&core, MEMORY_ORDERED, true, 0x2000 + 4 * i, 4, 7);
    }
    assert(total == 100 * UNCACHED_ORDERED_STORE);
    assert(uncached_price(&core, MEMORY_ORDERED, true, 0x1004, 8, 1) == 2 * UNCACHED_ORDERED_STORE);
    assert(uncached_price(&core, MEMORY_DEVICE, true, 0x1000, 8, 1) == UNCACHED_DEVICE_STORE);
    assert(uncached_price(&core, MEMORY_BUFFERED, true, 0x1000, 8, 1) == UNCACHED_BUFFERED_STORE);
    assert(uncached_share(MEMORY_ORDERED, UNCACHED_ORDERED_STORE) == UNCACHED_SHARED);
    assert(uncached_share(MEMORY_DEVICE, UNCACHED_DEVICE_STORE) == UNCACHED_DEVICE_STORE);
    assert(uncached_price(&core, MEMORY_BUFFERED, false, 0x1000, 16, 1) == 2 * UNCACHED_LOAD);
}

int main(void)
{
    assert(pman_pass(PMAN_ARM, PMAN_READ, 0x10c00000, 4));  /* absent, so all is open */
    bus = calloc(1, 256u << 20);
    video = calloc(1, 1u << 20);
    assert(bus && video);
    pman_attach(bus, video, NULL);
    assert(may(PMAN_ARM, PMAN_ANY, 0x10c00000));            /* the loader has not run yet */
    load();
    rights();
    stopped();
    maps();
    registers();
    prices();
    free(video);
    free(bus);
    return 0;
}
