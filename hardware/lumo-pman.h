/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The memory guard of the SX7, which its drivers call pman.
 *
 * One hub sits before each of the three memory channels. It compares every
 * access with a table of regions and stops the ones that no region grants.
 * The requester counts, not the program: each bus master belongs to one of
 * 31 security groups. The ARM cores alone have two, for their secure and
 * their normal state.
 *
 * This file owns the hub registers, the decision, the record of a stopped
 * access and the report for the host. Requesters ask before they touch RAM:
 * lumo-pman-bus.h for processors and QEMU's own controllers, and directly
 * the Mali (lumo-utgard.h), the 2D engine and the stream processor (lumo-sx7.c,
 * lumo-tsp.h), Ethernet (lumo-gmac.h) and the decoder process (avd-guest.h).
 * The sound outputs and the scan-out of pictures do not ask yet.
 *
 * What is known, and from where:
 *  - Registers, groups and attribute bits: the stock driver's error report
 *    and region list, and the comments of the stock region script.
 *  - The table: the stock loader programs these registers here, and the
 *    result equals the list read from a running M60-D1.
 *  - The BLOCKED registers for a data write: a report of the TV's driver about
 *    the AV processor, which also shows that such a stopped write is harmless.
 *  - Regions add up. The sound and video input buffers each have one region
 *    for the media processors and a second one that lets the normal ARM
 *    state write and nothing else. Only a union of both gives a use to it.
 *
 * What is assumed:
 *  - An address outside all regions is open. The loader runs before the
 *    first region is valid, and the HEVC work buffer at 0x80000000 has none.
 *  - A stopped read gives zeros and a stopped write is lost, without a bus
 *    error. The picture processor's stopped reads had no visible effect.
 *  - The BLOCKED registers keep the first access until INT_STATUS is clear.
 *  - Every BLOCKED_CMD has the unexplained bits of that report, and its ID is
 *    zero for all but the AV processor. The fields for the shape of a block
 *    transfer stay zero, as they were in the report.
 *
 * All processes of the board share the registers, and the report lies in the
 * host-only page at PMAN_PAGE, which no guest can reach. Without a call of
 * pman_attach the guard is absent and every access passes. Readers of the
 * table take no lock. A lock word in the report serializes the records.
 * Little-endian hosts only, like avd-guest.h. sim/sx7a_pman.py reads the
 * report. */
#ifndef LUMO_PMAN_H
#define LUMO_PMAN_H

#include <stdbool.h>
#include <stdint.h>

#define PMAN_HUBS    3u
#define PMAN_REGIONS 32u

/* Offsets in a hub. A region is its first byte, its last page, a mask of
 * groups and the attributes below. */
enum {
    PMAN_CMD = 0x20, PMAN_CMD_ID = 0x24, PMAN_CMD_BS = 0x28, PMAN_CMD_LINES = 0x2c,
    PMAN_CMD_STRIDE = 0x30, PMAN_CMD_ADDR = 0x34, PMAN_CMD_GROUP = 0x38, PMAN_CMD_REGION = 0x3c,
    PMAN_TABLE = 0x100, PMAN_TABLE_END = PMAN_TABLE + 0x20 * PMAN_REGIONS,
    PMAN_INT_DISABLE = 0xfd8, PMAN_INT_ENABLE = 0xfdc, /* write a mask of groups */
    PMAN_INT_STATUS = 0xfe0, PMAN_INT_ENABLED = 0xfe4, /* read */
    PMAN_INT_CLEAR = 0xfe8,                            /* write a mask of groups */
};

/* Attributes of a region, also used to name the kind of an access. */
#define PMAN_VALID   0x00001u
#define PMAN_CONTENT 0x00010u
#define PMAN_READ    0x00100u
#define PMAN_EXEC    0x01000u
#define PMAN_WRITE   0x10000u
#define PMAN_ANY     (PMAN_CONTENT | PMAN_READ | PMAN_EXEC | PMAN_WRITE)

/* Bits of BLOCKED_CMD. The driver explains two of them. A data write of the
 * AV processor also had the others on the TV. Their meaning is unknown. */
#define PMAN_CMD_IS_READ 0x1u
#define PMAN_CMD_IS_EXEC 0x4u
#define PMAN_CMD_OTHERS  0x2002u
#define PMAN_AV_CPU_ID   7u /* its BLOCKED_CMD_ID in the same report */

/* The requesters that the emulator tells apart. */
enum {
    PMAN_AV_CPU = 1, PMAN_ARM_SECURE = 2, PMAN_ARM = 3, PMAN_DISPLAY_CPU = 4,
    PMAN_GRAPHICS = 8, PMAN_DECODER = 9, PMAN_DEMUX = 10, PMAN_DEMUX_READ = 11,
    PMAN_USB = 16, PMAN_ETHERNET = 17, PMAN_SDIO = 18, PMAN_GROUPS = 31,
};

/* The host's report: header words, stopped accesses per group, then one row
 * for each group, kind and MiB. An odd PMAN_SEQUENCE marks a change under way. */
#define PMAN_PAGE 0x90000u
#define PMAN_V1   0x314e4d50u /* "PMN1" */
#define PMAN_ROWS 64u
enum { PMAN_MAGIC, PMAN_GENERATION, PMAN_LOCK, PMAN_SEQUENCE, PMAN_USED, PMAN_LOST, PMAN_COUNTS = 16,
       PMAN_FIRST_ROW = PMAN_COUNTS + 32 };
enum { PMAN_ROW_KEY, PMAN_ROW_LOW, PMAN_ROW_HIGH, PMAN_ROW_COUNT, PMAN_ROW_REGIONS, PMAN_ROW_PC,
       PMAN_ROW_FIRST_MS, PMAN_ROW_LAST_MS, PMAN_ROW_WORDS };
/* A key is the group, the kind in bits 9:8, PMAN_FILL and the MiB from bit 16. */
enum { PMAN_KIND_WRITE, PMAN_KIND_READ, PMAN_KIND_EXEC, PMAN_KIND_CONTENT };
#define PMAN_FILL 0x1000u /* a read that a cached write needs to fill its line */

static uint8_t *pman_bus;
static uint32_t *pman_page;
static uint32_t (*pman_ms)(void); /* the guest's clock, or NULL */

static inline uint32_t pman_get(uint32_t offset)
{
    return __atomic_load_n((uint32_t *)(pman_bus + offset), __ATOMIC_ACQUIRE);
}

static inline void pman_put(uint32_t offset, uint32_t value)
{
    __atomic_store_n((uint32_t *)(pman_bus + offset), value, __ATOMIC_RELEASE);
}

/* Offset of a hub's registers in the shared register file. */
static inline uint32_t pman_base(unsigned hub)
{
    return hub == 0 ? 0x05005000u : hub == 1 ? 0x05008000u : 0x05036000u;
}

/* The channel behind an address: 0 to 1 GiB, from 2 GiB, 1 to 2 GiB. */
static inline unsigned pman_hub(uint32_t address)
{
    return address < 0x40000000u ? 0 : address < 0x80000000u ? 2 : 1;
}

/* registers is the shared file, page the host's report. Every process of the
 * board calls this once before its first access. */
static inline void pman_attach(uint8_t *registers, uint8_t *video, uint32_t (*ms)(void))
{
    pman_bus = registers;
    pman_ms = ms;
    pman_page = (uint32_t *)(video + PMAN_PAGE);
    __atomic_store_n(&pman_page[PMAN_MAGIC], PMAN_V1, __ATOMIC_RELEASE);
}

/* Changes with every change of a table. Requesters that keep a map of what
 * they may reach compare it before they use the map. */
static inline uint32_t pman_generation(void)
{
    return pman_page ? __atomic_load_n(&pman_page[PMAN_GENERATION], __ATOMIC_ACQUIRE) : 0;
}

typedef struct {
    uint32_t allowed; /* attribute bits */
    uint32_t regions; /* the valid regions that cover the address, 0 for none */
} PmanRight;

static inline PmanRight pman_right(unsigned group, uint32_t address)
{
    PmanRight right = {0, 0};
    uint32_t table = pman_base(pman_hub(address)) + PMAN_TABLE;
    for (unsigned i = 0; i < PMAN_REGIONS; i++, table += 0x20) {
        uint32_t attributes = pman_get(table + 12);
        if (!(attributes & PMAN_VALID) || address < (pman_get(table) & ~0xfffu) ||
            address > (pman_get(table + 4) | 0xfffu)) {
            continue;
        }
        right.regions |= 1u << i;
        if (pman_get(table + 8) >> group & 1) {
            right.allowed |= attributes & PMAN_ANY;
        }
    }
    if (!right.regions) {
        right.allowed = PMAN_ANY;
    }
    return right;
}

/* The next address after this one where other regions can apply. */
static inline uint64_t pman_edge(uint32_t address)
{
    uint32_t table = pman_base(pman_hub(address)) + PMAN_TABLE;
    uint64_t edge = address < 0x40000000u ? 0x40000000u : address < 0x80000000u ? 0x80000000u : 1ull << 32;
    for (unsigned i = 0; i < PMAN_REGIONS; i++, table += 0x20) {
        if (pman_get(table + 12) & PMAN_VALID) {
            uint64_t first = pman_get(table) & ~0xfffu, next = (pman_get(table + 4) | 0xfffull) + 1;
            edge = first > address && first < edge ? first : edge;
            edge = next > address && next < edge ? next : edge;
        }
    }
    return edge;
}

static inline void pman_note(uint32_t key, uint32_t address, uint32_t regions, uint32_t pc)
{
    uint32_t *row = pman_page + PMAN_FIRST_ROW, used = pman_page[PMAN_USED];
    uint32_t now = pman_ms ? pman_ms() : 0;
    key |= address >> 20 << 16;
    __atomic_add_fetch(&pman_page[PMAN_SEQUENCE], 1, __ATOMIC_SEQ_CST);
    pman_page[PMAN_COUNTS + (key & 31)]++;
    unsigned n = 0;
    for (; n < used && row[PMAN_ROW_KEY] != key; n++, row += PMAN_ROW_WORDS) {
    }
    if (n == PMAN_ROWS) {
        pman_page[PMAN_LOST]++;
    } else {
        if (n == used) {
            row[PMAN_ROW_KEY] = key;
            row[PMAN_ROW_LOW] = address;
            row[PMAN_ROW_HIGH] = address;
            row[PMAN_ROW_COUNT] = 0;
            row[PMAN_ROW_REGIONS] = regions;
            row[PMAN_ROW_PC] = pc;
            row[PMAN_ROW_FIRST_MS] = now;
            pman_page[PMAN_USED] = used + 1;
        }
        row[PMAN_ROW_LOW] = address < row[PMAN_ROW_LOW] ? address : row[PMAN_ROW_LOW];
        row[PMAN_ROW_HIGH] = address > row[PMAN_ROW_HIGH] ? address : row[PMAN_ROW_HIGH];
        row[PMAN_ROW_COUNT]++;
        row[PMAN_ROW_LAST_MS] = now;
    }
    __atomic_add_fetch(&pman_page[PMAN_SEQUENCE], 1, __ATOMIC_SEQ_CST);
}

/* Record a stopped access of one kind: BLOCKED registers, INT_STATUS, report. */
static inline void pman_block(unsigned group, uint32_t kind, uint32_t address, uint32_t regions,
                              uint32_t flags, uint32_t pc)
{
    if (!pman_page) {
        return;
    }
    uint32_t hub = pman_base(pman_hub(address));
    unsigned code = kind & PMAN_WRITE ? PMAN_KIND_WRITE : kind & PMAN_READ ? PMAN_KIND_READ :
                    kind & PMAN_EXEC ? PMAN_KIND_EXEC : PMAN_KIND_CONTENT;
    while (__atomic_exchange_n(&pman_page[PMAN_LOCK], 1, __ATOMIC_ACQUIRE)) {
    }
    if (!pman_get(hub + PMAN_INT_STATUS)) {
        pman_put(hub + PMAN_CMD, PMAN_CMD_OTHERS | (code == PMAN_KIND_WRITE ? 0 : PMAN_CMD_IS_READ) |
                 (code == PMAN_KIND_EXEC ? PMAN_CMD_IS_EXEC : 0));
        pman_put(hub + PMAN_CMD_ID, group == PMAN_AV_CPU ? PMAN_AV_CPU_ID : 0);
        for (unsigned field = PMAN_CMD_BS; field <= PMAN_CMD_STRIDE; field += 4) {
            pman_put(hub + field, 0);
        }
        pman_put(hub + PMAN_CMD_ADDR, address);
        pman_put(hub + PMAN_CMD_GROUP, group);
        pman_put(hub + PMAN_CMD_REGION, regions);
    }
    __atomic_or_fetch((uint32_t *)(pman_bus + hub + PMAN_INT_STATUS), 1u << group, __ATOMIC_SEQ_CST);
    pman_note(group | code << 8 | flags, address, regions, pc);
    __atomic_store_n(&pman_page[PMAN_LOCK], 0, __ATOMIC_RELEASE);
}

/* May this group do this with all of these bytes? Stops and records the
 * access at its first forbidden byte. flags and pc only go to the report. */
static inline bool pman_pass_from(unsigned group, uint32_t kind, uint32_t address, uint64_t bytes,
                                  uint32_t flags, uint32_t pc)
{
    if (!pman_page) {
        return true;
    }
    for (uint64_t at = address, end = at + bytes; at < end && at >> 32 == 0; at = pman_edge(at)) {
        PmanRight right = pman_right(group, at);
        uint32_t refused = kind & ~right.allowed;
        if (refused) {
            pman_block(group, refused, at, right.regions, flags, pc);
            return false;
        }
    }
    return true;
}

static inline bool pman_pass(unsigned group, uint32_t kind, uint32_t address, uint64_t bytes)
{
    return pman_pass_from(group, kind, address, bytes, 0, 0);
}

/* What one busy requester may do in each MiB, for a check without the table.
 * Its owner calls pman_map_sync between jobs, from the thread that uses it. */
typedef struct {
    uint32_t generation;
    uint8_t open[4096]; /* 1 all reads, 2 all writes. Otherwise ask the table. */
} PmanMap;

static inline void pman_map_sync(PmanMap *map, unsigned group)
{
    uint32_t generation = pman_generation();
    if (!pman_page || (map->generation == generation && map->open[4095] & 4)) {
        return;
    }
    for (unsigned i = 0; i < 4096; i++) {
        map->open[i] = 7; /* bit 2 marks a map that was built */
    }
    for (uint64_t at = 0, next; at >> 32 == 0; at = next) {
        uint32_t allowed = pman_right(group, at).allowed;
        unsigned missing = (allowed & PMAN_READ ? 0 : 1) | (allowed & PMAN_WRITE ? 0 : 2);
        next = pman_edge(at);
        for (uint64_t mib = at >> 20; missing && mib <= (next - 1) >> 20; mib++) {
            map->open[mib] &= ~missing;
        }
    }
    map->generation = generation;
}

/* For an access inside one page. kind is PMAN_READ or PMAN_WRITE. */
static inline bool pman_map_pass(const PmanMap *map, unsigned group, uint32_t kind,
                                 uint32_t address, uint32_t bytes)
{
    return map->open[address >> 20] & (kind == PMAN_READ ? 1 : 2) || pman_pass(group, kind, address, bytes);
}

/* Is the interrupt line of this hub up? */
static inline bool pman_pending(unsigned hub)
{
    return pman_page &&
           pman_get(pman_base(hub) + PMAN_INT_STATUS) & pman_get(pman_base(hub) + PMAN_INT_ENABLED);
}

/* A processor stores to a register. Returns false if it is not one of a hub.
 * Otherwise the store is done, and pman_generation and pman_pending may have
 * changed. */
static inline bool pman_write(uint32_t reg, unsigned size, uint32_t value)
{
    uint32_t offset = reg & 0x0fffffffu, page = offset & ~0xfffu, at = offset & 0xffcu;
    if (!pman_page || (page != pman_base(0) && page != pman_base(1) && page != pman_base(2))) {
        return false;
    }
    unsigned shift = 8 * (offset & 3);
    uint32_t mask = (size >= 4 ? ~0u : (1u << 8 * size) - 1) << shift;
    value = value << shift & mask;
    uint32_t *enabled = (uint32_t *)(pman_bus + page + PMAN_INT_ENABLED);
    switch (at) {
    case PMAN_INT_ENABLE:
        __atomic_or_fetch(enabled, value, __ATOMIC_SEQ_CST);
        break;
    case PMAN_INT_DISABLE:
        __atomic_and_fetch(enabled, ~value, __ATOMIC_SEQ_CST);
        break;
    case PMAN_INT_CLEAR:
        __atomic_and_fetch((uint32_t *)(pman_bus + page + PMAN_INT_STATUS), ~value, __ATOMIC_SEQ_CST);
        break;
    case PMAN_INT_STATUS:
    case PMAN_INT_ENABLED:
        break;
    default:
        if (at >= PMAN_CMD && at <= PMAN_CMD_REGION) {
            break;
        }
        uint32_t old = pman_get(page + at), word = (old & ~mask) | value;
        pman_put(page + at, word);
        if (word != old && at >= PMAN_TABLE && at < PMAN_TABLE_END) {
            __atomic_add_fetch(&pman_page[PMAN_GENERATION], 1, __ATOMIC_SEQ_CST);
        }
    }
    return true;
}

#endif
