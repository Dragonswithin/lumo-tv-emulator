/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7A transport stream processor (TSP): start handshake, command ring and
 * the two memory DMA ports that feed it. The stock media player sends .ts
 * files through this path. Web applications demultiplex in software.
 *
 * The TSP is a small core with 32 KiB of memory. Its driver loads microcode
 * there, then uses descriptor tables in the same memory that the AV core
 * reads too. This model never executes the microcode. It keeps those tables
 * in the shared register page and does the part of its work that playback
 * from memory needs:
 *  - A loaded core reports itself running, sets the ready word that the
 *    driver cleared, and prepares its command and message rings.
 *  - The command doorbell consumes the queued words at once. Only "PID
 *    changed" has an effect: that channel waits for its next PES packet.
 *  - A validated DMA slot sends its descriptor list through the packet
 *    parser. Packets of 188 bytes, or 192 with a leading time stamp, go to
 *    the elementary stream rings of the matching channels as PES packets
 *    with their headers. The stock player tells its decoder to take the
 *    time stamps from there.
 *
 * tsp_write() runs after each ARM store to the register page, under the QEMU
 * big lock. A transfer therefore completes within the store that starts it,
 * with all data in the rings before the completion interrupt. The driver
 * accepts that; the pacing of 192-byte packets by their time stamps is not
 * modeled. SX7Tsp holds only parser state. Starting the core clears it.
 *
 * A packet that does not fit is dropped, and its channel resumes at the next
 * PES packet. A list that leaves the first GiB, does not run from memory to
 * the port, or has no last entry ends without a completion interrupt.
 *
 * Registers, tables and bits come from the stock driver's use. Three points
 * are inferred: flag bit 17 of a channel keeps the PES headers, because only
 * the bare stream type clears it. The rings fill the gaps between the
 * tables of the loaded image. The start and validate bits clear themselves.
 *
 * Not modeled: bare streams, sections, PES packets for subtitles, recording,
 * PCR and message interrupts, broadcast inputs and descrambling. Scrambled
 * packets are dropped. */
#ifndef LUMO_TSP_H
#define LUMO_TSP_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "lumo-pman.h"

#define TSP_BUS     0xe0000000u /* ARM address minus bus address */
#define TSP_MEMORY  0xf5090000u
#define TSP_READY   0xf5090020u /* bit 0 */
#define TSP_CONTROL 0xf5098000u
#define TSP_STATUS  0xf5098004u /* bit 0: the core is running */
#define TSP_COMMAND 0xf5098034u /* bit 1: the command ring has new words */
#define TSP_START   3u          /* both control bits are needed */

/* Words in core memory that describe a table: offset in bits 15:0, entry
 * size in 23:16 and number of entries in 31:24. */
#define TSP_MASKS    0xf509002cu
#define TSP_COMMANDS 0xf5090034u
#define TSP_MESSAGES 0xf5090038u
#define TSP_CHANNELS 0xf509003cu
#define TSP_STREAMS  0xf5090058u
#define TSP_PID_CHANGE 1u /* command code; the channel is in bits 15:8 */

/* The router in front of the core has one word per channel. */
#define TSP_PORT_MODE 0xf5099200u /* one per DMA port, 0x20 apart */
#define TSP_ROUTER    0xf5099400u
#define TSP_ENABLED   0x00010000u /* here and in the channel's own flags */
#define TSP_FROM_DMA  0x00040000u /* the port number is in bits 22:20 */
#define TSP_KEEP_PES  0x00020000u /* channel flag */

#define TSP_DMA        0xf5099800u /* one block per port, 0x100 apart */
#define TSP_DMA_LIST   0x04u       /* slot A, then slot B */
#define TSP_DMA_EVENTS 0xe0u
#define TSP_DMA_ENABLE 0xe4u
#define TSP_DMA_CLEAR  0xe8u
#define TSP_DMA_IRQ    (74 - 32)   /* port 0; port 1 has the next line */
#define TSP_PORTS      2u

enum { /* DMA control bits, then event bits */
    TSP_DMA_ON = 1u << 0,
    TSP_DMA_GO = 1u << 1,
    TSP_DMA_STOP = 1u << 3,
    TSP_DMA_VALID = 1u << 4, /* slot A; slot B is the next bit */
    TSP_DMA_STOPPED = 1u << 1,
    TSP_DMA_DONE = 1u << 5, /* slot A; slot B is the next bit */
};

#define TSP_ADDRESS 0x3fffffffu /* the bits above it count ring wraps */
#define TSP_MAX_CHANNELS 96u
#define TSP_MAX_LIST 128u /* the driver's own limit on list entries */
#define TSP_PACKET 188u

typedef struct {
    uint8_t packet[TSP_PORTS][TSP_PACKET + 4]; /* the part received so far */
    unsigned fill[TSP_PORTS];
    bool started[TSP_MAX_CHANNELS]; /* a PES packet began since enabling */
} SX7Tsp;

typedef struct {
    unsigned channel, pid;
    uint32_t ring; /* ARM address of the descriptor */
} SX7TspRoute;

/* Append to one ring, or leave it alone when the data does not fit. The
 * descriptor is write, read, start, end, a watermark and a copy of write.
 * To the driver, equal pointers mean a full ring if write has wrapped once
 * more than read. This side never fills the last byte. */
static inline bool tsp_append(uint8_t *bus, uint8_t *ram, uint32_t ring,
                              const uint8_t *data, uint32_t size)
{
    uint32_t write = sx7_get(bus, ring, 4), read = sx7_get(bus, ring + 4, 4);
    uint32_t start = sx7_get(bus, ring + 8, 4), end = sx7_get(bus, ring + 12, 4);
    uint32_t head = write & TSP_ADDRESS, tail = read & TSP_ADDRESS;
    if (start >= end || end > TSP_ADDRESS || head < start || head >= end ||
        tail < start || tail > end) {
        return false;
    }
    /* The player leaves read at the end after data that filled the ring up to
     * there. Write returns to the start at once, so this counts correctly. */
    uint32_t length = end - start;
    uint32_t used = head < tail ? head + length - tail : head - tail;
    if (head == tail && write >> 30 == ((read >> 30) + 1) % 4) {
        used = length;
    }
    if (size >= length - used) {
        return false;
    }
    uint32_t first = size < end - head ? size : end - head;
    /* The memory guard can stop the data. The pointers move all the same. */
    if (pman_pass(PMAN_DEMUX, PMAN_WRITE, head, first)) {
        memcpy(ram + head, data, first);
    }
    if (pman_pass(PMAN_DEMUX, PMAN_WRITE, start, size - first)) {
        memcpy(ram + start, data + first, size - first);
    }
    head += size;
    write &= ~TSP_ADDRESS;
    if (head >= end) {
        head -= length;
        write += TSP_ADDRESS + 1;
    }
    sx7_put(bus, ring + 20, 4, write | head);
    sx7_put(bus, ring, 4, write | head);
    return true;
}

/* The channels that take PES packets from this DMA port. The router and the
 * core each hold the PID and an enable bit. */
static inline unsigned tsp_routes(uint8_t *bus, unsigned port, SX7TspRoute *route)
{
    uint32_t channels = sx7_get(bus, TSP_CHANNELS, 4);
    uint32_t rings = sx7_get(bus, TSP_STREAMS, 4);
    unsigned n = 0;
    for (unsigned i = 0; i < channels >> 24 && i < TSP_MAX_CHANNELS; i++) {
        uint32_t router = sx7_get(bus, TSP_ROUTER + 4 * i, 4);
        if (!(router & TSP_ENABLED) || !(router & TSP_FROM_DMA) || (router >> 20 & 7) != port) {
            continue;
        }
        uint32_t entry = TSP_MEMORY + (channels & 0xffff) + i * (channels >> 16 & 0xff);
        uint32_t flags = sx7_get(bus, entry, 4);
        uint32_t ring = sx7_get(bus, entry + 4, 4) & 0xff;
        if (!(flags & TSP_ENABLED) || !(flags & TSP_KEEP_PES) || (flags >> 20 & 3) != 1 ||
            ((flags ^ router) & 0x1fff) || ring >= rings >> 24) {
            continue;
        }
        route[n++] = (SX7TspRoute){
            i, flags & 0x1fff, TSP_MEMORY + (rings & 0xffff) + ring * (rings >> 16 & 0xff),
        };
    }
    return n;
}

/* One 188-byte packet, starting at its sync byte. */
static inline void tsp_packet(SX7Tsp *t, uint8_t *bus, uint8_t *ram, const uint8_t *packet,
                              const SX7TspRoute *route, unsigned routes)
{
    unsigned pid = (packet[1] & 0x1f) << 8 | packet[2];
    unsigned skip = 4 + (packet[3] & 0x20 ? 1 + packet[4] : 0);
    bool error = packet[1] & 0x80, scrambled = packet[3] & 0xc0, payload = packet[3] & 0x10;
    if (error || scrambled || !payload || skip >= TSP_PACKET) {
        return;
    }
    for (unsigned i = 0; i < routes; i++) {
        if (route[i].pid != pid) {
            continue;
        }
        bool *started = &t->started[route[i].channel];
        if (*started || (packet[1] & 0x40)) {
            *started = tsp_append(bus, ram, route[i].ring, packet + skip, TSP_PACKET - skip);
        }
    }
}

/* Cut the bytes of one port into packets. A packet may span two transfers.
 * Without a sync byte in the right place, slide to the next candidate. */
static inline void tsp_feed(SX7Tsp *t, uint8_t *bus, uint8_t *ram, unsigned port,
                            uint32_t source, uint32_t size,
                            const SX7TspRoute *route, unsigned routes)
{
    uint8_t *packet = t->packet[port];
    unsigned stamp = sx7_get(bus, TSP_PORT_MODE + 0x20 * port, 4) & 0x10 ? 4 : 0;
    unsigned whole = TSP_PACKET + stamp;
    if (t->fill[port] >= whole) {
        t->fill[port] = 0; /* the packet size has changed */
    }
    while (size) {
        unsigned fill = t->fill[port];
        unsigned take = size < whole - fill ? size : whole - fill;
        if (pman_pass(PMAN_DEMUX_READ, PMAN_READ, source, take)) {
            memcpy(packet + fill, ram + source, take);
        } else {
            memset(packet + fill, 0, take);
        }
        source += take;
        size -= take;
        fill += take;
        if (fill == whole) {
            unsigned next = whole;
            if (packet[stamp] == 0x47) {
                tsp_packet(t, bus, ram, packet + stamp, route, routes);
            } else {
                for (next = 1; next + stamp < whole && packet[next + stamp] != 0x47; next++) {
                }
            }
            fill -= next;
            memmove(packet, packet + next, fill);
        }
        t->fill[port] = fill;
    }
}

/* Run one descriptor list. An entry is source, destination, sizes less one
 * (source in the low half) and control: a direction in bits 3:2 with 1 for
 * memory to port, and bits 5:4 on the last entry. */
static inline bool tsp_transfer(SX7Tsp *t, uint8_t *bus, uint8_t *ram, unsigned port, uint32_t list)
{
    SX7TspRoute route[TSP_MAX_CHANNELS];
    unsigned routes = tsp_routes(bus, port, route);
    for (unsigned i = 0; i < TSP_MAX_LIST; i++, list += 16) {
        uint32_t entry[4];
        if (list > TSP_ADDRESS + 1 - sizeof(entry) ||
            !pman_pass(PMAN_DEMUX_READ, PMAN_READ, list, sizeof(entry))) {
            return false;
        }
        memcpy(entry, ram + list, sizeof(entry));
        uint32_t size = (entry[2] & 0xffff) + 1;
        if ((entry[3] >> 2 & 3) != 1 || entry[0] > TSP_ADDRESS + 1 - size) {
            return false;
        }
        tsp_feed(t, bus, ram, port, entry[0], size, route, routes);
        if (entry[3] & 0x30) {
            return true;
        }
    }
    return false;
}

static inline void tsp_dma_control(SX7Tsp *t, uint8_t *bus, uint8_t *ram, unsigned port)
{
    uint32_t block = TSP_DMA + 0x100 * port;
    uint32_t control = sx7_get(bus, block, 4);
    uint32_t events = sx7_get(bus, block + TSP_DMA_EVENTS, 4);
    if (control & TSP_DMA_STOP) {
        /* No transfer outlives its own store, so there is nothing to abort. */
        control &= TSP_DMA_ON;
        events |= TSP_DMA_STOPPED;
    }
    bool ran = false;
    for (unsigned slot = 0; slot < 2; slot++) {
        uint32_t need = TSP_DMA_ON | TSP_DMA_GO | TSP_DMA_VALID << slot;
        if ((control & need) != need) {
            continue;
        }
        if (tsp_transfer(t, bus, ram, port, sx7_get(bus, block + TSP_DMA_LIST + 4 * slot, 4))) {
            events |= TSP_DMA_DONE << slot;
        }
        control &= ~(TSP_DMA_VALID << slot);
        ran = true;
    }
    if (ran) {
        control &= ~TSP_DMA_GO;
    }
    sx7_put(bus, block, 4, control);
    sx7_put(bus, block + TSP_DMA_EVENTS, 4, events);
}

/* Give each descriptor of a table an equal part of the free space up to the
 * next table: write, read, start and end as bus addresses. */
static inline void tsp_rings(uint8_t *bus, uint32_t table, uint32_t next)
{
    uint32_t word = sx7_get(bus, table, 4);
    uint32_t count = word >> 24, entry = word & 0xffff, step = word >> 16 & 0xff;
    uint32_t start = entry + count * step, end = sx7_get(bus, next, 4) & 0xffff;
    if (!count || step < 16 || start >= end) {
        return;
    }
    uint32_t size = (end - start) / count & ~3u;
    for (; count; count--, entry += step, start += size) {
        uint32_t base = TSP_MEMORY - TSP_BUS + start;
        sx7_put(bus, TSP_MEMORY + entry, 4, base);
        sx7_put(bus, TSP_MEMORY + entry + 4, 4, base);
        sx7_put(bus, TSP_MEMORY + entry + 8, 4, base);
        sx7_put(bus, TSP_MEMORY + entry + 12, 4, base + size);
    }
}

/* Consume the command ring. The busy flag at +0x38 was never set. */
static inline void tsp_commands(SX7Tsp *t, uint8_t *bus)
{
    uint32_t ring = TSP_MEMORY + (sx7_get(bus, TSP_COMMANDS, 4) & 0xffff);
    uint32_t write = sx7_get(bus, ring, 4), read = sx7_get(bus, ring + 4, 4);
    uint32_t start = sx7_get(bus, ring + 8, 4), end = sx7_get(bus, ring + 12, 4);
    uint32_t base = TSP_MEMORY - TSP_BUS;
    if (start < base || start >= end || end > base + 0x8000 || ((write | read | start | end) & 3) ||
        write < start || write >= end || read < start || read >= end) {
        return;
    }
    while (read != write) {
        uint32_t word = sx7_get(bus, read + TSP_BUS, 4);
        unsigned channel = word >> 8 & 0xff;
        if ((word & 0xff) == TSP_PID_CHANGE && channel < TSP_MAX_CHANNELS) {
            t->started[channel] = false;
        }
        read = read + 4 == end ? start : read + 4;
    }
    sx7_put(bus, ring + 4, 4, read);
}

/* The interrupt line of one DMA port. */
static inline bool tsp_dma_pending(uint8_t *bus, unsigned port)
{
    uint32_t block = TSP_DMA + 0x100 * port;
    return sx7_get(bus, block + TSP_DMA_EVENTS, 4) & sx7_get(bus, block + TSP_DMA_ENABLE, 4);
}

/* Act on a stored word. True: the DMA interrupt lines may have changed. */
static inline bool tsp_write(SX7Tsp *t, uint8_t *bus, uint8_t *ram, uint32_t reg)
{
    reg &= ~3u;
    if (reg == TSP_CONTROL) {
        uint32_t status = sx7_get(bus, TSP_STATUS, 4);
        bool start = (sx7_get(bus, TSP_CONTROL, 4) & TSP_START) == TSP_START &&
                     sx7_get(bus, TSP_MEMORY, 4);
        if (start && !(status & 1)) {
            memset(t, 0, sizeof(*t));
            tsp_rings(bus, TSP_COMMANDS, TSP_MESSAGES);
            tsp_rings(bus, TSP_MESSAGES, TSP_MASKS);
            sx7_put(bus, TSP_READY, 4, sx7_get(bus, TSP_READY, 4) | 1);
        }
        sx7_put(bus, TSP_STATUS, 4, (status & ~1u) | start);
    } else if (reg == TSP_COMMAND) {
        if (sx7_get(bus, TSP_COMMAND, 4) & 2) {
            tsp_commands(t, bus);
        }
    } else if (reg - TSP_DMA < 0x100 * TSP_PORTS) {
        unsigned port = (reg - TSP_DMA) >> 8;
        uint32_t block = TSP_DMA + 0x100 * port;
        if (reg == block) {
            tsp_dma_control(t, bus, ram, port);
        } else if (reg == block + TSP_DMA_CLEAR) {
            uint32_t events = sx7_get(bus, block + TSP_DMA_EVENTS, 4);
            sx7_put(bus, block + TSP_DMA_EVENTS, 4, events & ~sx7_get(bus, reg, 4));
            sx7_put(bus, reg, 4, 0);
        }
        return true;
    }
    return false;
}

#endif
