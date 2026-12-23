/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks for the transport stream processor model in hardware/lumo-tsp.h:
 * the start handshake, the command ring, and transport packets sent through
 * the memory DMA ports into elementary stream rings.
 *
 * The register accesses follow the order of the stock driver. The core
 * image is a few made-up table words at offsets that the real image does
 * not use, and all packets are built here. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static uint8_t bus[0xa000], ram[0x100000];

static uint8_t *cell(uint32_t reg, unsigned size)
{
    assert(size == 4 && !(reg & 3) && reg >= 0xf5090000 && reg < 0xf5090000 + sizeof(bus));
    return bus + (reg - 0xf5090000);
}

static uint32_t sx7_get(uint8_t *base, uint32_t reg, unsigned size)
{
    uint32_t word;
    assert(base == bus);
    memcpy(&word, cell(reg, size), 4);
    return word;
}

static void sx7_put(uint8_t *base, uint32_t reg, unsigned size, uint32_t word)
{
    assert(base == bus);
    memcpy(cell(reg, size), &word, 4);
}

#include "../hardware/lumo-tsp.h"

static SX7Tsp tsp;

static uint32_t get(uint32_t reg)
{
    return sx7_get(bus, reg, 4);
}

static bool put(uint32_t reg, uint32_t value)
{
    sx7_put(bus, reg, 4, value);
    return tsp_write(&tsp, bus, ram, reg);
}

/* The made-up image: table offsets inside core memory. */
enum { COMMANDS = 0x100, MESSAGES = 0x130, MASKS = 0x1d0, CHANNELS = 0x200, STREAMS = 0x300 };
enum { CHANNEL_COUNT = 8, STREAM_COUNT = 4 };
enum { LIST = 0x1000, SOURCE = 0x2000, RINGS = 0x80000, RING = 0x4000 };

static uint32_t stream(unsigned n)
{
    return TSP_MEMORY + STREAMS + 40 * n;
}

static void load(void)
{
    memset(bus, 0, sizeof(bus));
    put(TSP_MEMORY, 0x12345678);
    put(TSP_COMMANDS, 1u << 24 | 16 << 16 | COMMANDS);
    put(TSP_MESSAGES, 2u << 24 | 16 << 16 | MESSAGES);
    put(TSP_MASKS, 2u << 24 | 8 << 16 | MASKS);
    put(TSP_CHANNELS, (uint32_t)CHANNEL_COUNT << 24 | 12 << 16 | CHANNELS);
    put(TSP_STREAMS, (uint32_t)STREAM_COUNT << 24 | 40 << 16 | STREAMS);
    for (unsigned i = 0; i < CHANNEL_COUNT; i++) {
        put(TSP_MEMORY + CHANNELS + 12 * i, 0x1fff);
        put(TSP_ROUTER + 4 * i, 0x1fff);
    }
    put(TSP_READY, 0);
}

static void handshake(void)
{
    /* Nothing loaded: the core never reports ready. */
    put(TSP_CONTROL, 0x40000000 | TSP_START);
    assert(!get(TSP_READY) && !get(TSP_STATUS));
    put(TSP_CONTROL, 0x40000000);

    /* Loading the image clears the ready word. Only both bits start it. */
    load();
    memset(&tsp, 0xff, sizeof(tsp));
    put(TSP_CONTROL, 0x40000001);
    assert(!get(TSP_READY) && !get(TSP_STATUS) && tsp.fill[0]);
    put(TSP_CONTROL, 0x40000003);
    assert(get(TSP_READY) == 1 && get(TSP_STATUS) == 1);
    assert(get(TSP_CONTROL) == 0x40000003 && !tsp.fill[0] && !tsp.started[0]);

    /* One command ring and two message rings share the gaps after their
     * tables. Their pointers are bus addresses. */
    const uint32_t base = 0x15090000;
    const uint32_t expected[3][4] = {
        {base + 0x110, base + 0x110, base + 0x110, base + 0x130},
        {base + 0x150, base + 0x150, base + 0x150, base + 0x190},
        {base + 0x190, base + 0x190, base + 0x190, base + 0x1d0},
    };
    assert(!memcmp(bus + COMMANDS, expected[0], 16));
    assert(!memcmp(bus + MESSAGES, expected[1], 32));

    /* A running core does not repeat the handshake. */
    put(TSP_READY, 0);
    put(TSP_CONTROL, 0x40300c03);
    assert(!get(TSP_READY) && get(TSP_STATUS) == 1);

    /* Stopping clears the running flag. Other status bits survive. */
    sx7_put(bus, TSP_STATUS, 4, 0x101);
    put(TSP_CONTROL, 0x40300c00);
    assert(get(TSP_STATUS) == 0x100);
    put(TSP_CONTROL, 0x40300c03);
    assert(get(TSP_READY) == 1 && get(TSP_STATUS) == 0x101);
}

/* Queue a word through the write pointer and ring the doorbell. */
static void command(uint32_t word)
{
    uint32_t ring = TSP_MEMORY + COMMANDS, write = get(ring);
    sx7_put(bus, write + 0xe0000000u, 4, word);
    put(ring, write + 4 == get(ring + 12) ? get(ring + 8) : write + 4);
    put(TSP_COMMAND, get(TSP_COMMAND) | 2);
    assert(!get(TSP_COMMAND + 4)); /* never busy */
    assert(get(ring + 4) == get(ring));
}

static void commands(void)
{
    uint32_t ring = TSP_MEMORY + COMMANDS, first = get(ring);
    memset(tsp.started, true, sizeof(tsp.started));
    for (unsigned i = 0; i < 8; i++) {
        command(i << 24 | 8); /* no effect */
        assert(tsp.started[i]);
    }
    assert(get(ring) == first); /* eight words fill this ring once */
    command(5 << 8 | TSP_PID_CHANGE);
    assert(!tsp.started[5] && tsp.started[4] && tsp.started[6]);
    command(200 << 8 | TSP_PID_CHANGE); /* no such channel */

    /* Without prepared rings the doorbell does nothing. */
    uint32_t saved = get(ring + 12);
    put(ring + 12, 0);
    sx7_put(bus, ring, 4, first);
    put(TSP_COMMAND, 2);
    assert(get(ring + 4) == first + 8);
    put(ring + 12, saved);
    put(TSP_COMMAND, 2);
    assert(get(ring + 4) == first);
}

static void reset_ring(unsigned n)
{
    uint32_t start = RINGS + n * RING;
    const uint32_t words[7] = {start, start, start, start + RING, 0, start, 0};
    memcpy(bus + STREAMS + 40 * n, words, sizeof(words));
    memset(ram + start, 0xee, RING);
}

/* Route a PID from a DMA port to a ring as the driver does. */
static void channel(unsigned n, unsigned pid, unsigned port, unsigned ring)
{
    uint32_t entry = TSP_MEMORY + CHANNELS + 12 * n;
    put(TSP_ROUTER + 4 * n, pid | TSP_FROM_DMA | port << 20);
    put(entry, 0x160000 | pid);
    put(entry + 4, 3 << 8 | ring);
    put(TSP_ROUTER + 4 * n, get(TSP_ROUTER + 4 * n) | TSP_ENABLED);
    command(n << 8 | TSP_PID_CHANGE);
    put(entry, get(entry) | TSP_ENABLED);
}

/* One packet with a recognizable payload. Returns the payload size. */
static unsigned packet(uint8_t *out, unsigned pid, unsigned flags, uint8_t fill, unsigned pad)
{
    memset(out, 0xff, TSP_PACKET);
    out[0] = 0x47;
    out[1] = flags >> 8 | pid >> 8;
    out[2] = pid;
    out[3] = flags;
    unsigned skip = 4;
    if (flags & 0x20) {
        out[4] = pad;
        skip += 1 + pad;
    }
    if (skip >= TSP_PACKET) {
        return 0;
    }
    for (unsigned i = skip; i < TSP_PACKET; i++) {
        out[i] = fill + i;
    }
    return TSP_PACKET - skip;
}

enum { BEGIN = 0x4010, NEXT = 0x0010, PADDED = 0x0030 };

/* Describe the source in chunks, validate a slot and return the events. */
static uint32_t transfer(unsigned port, unsigned slot, uint32_t source, uint32_t size, uint32_t chunk)
{
    uint32_t block = TSP_DMA + 0x100 * port, words[4], n = 0;
    assert(size);
    for (uint32_t done = 0; done < size; n++) {
        uint32_t part = size - done < chunk ? size - done : chunk;
        words[0] = source + done;
        words[1] = 0;
        words[2] = part - 1;
        words[3] = 0x86 | (done + part == size ? 0x30 : 0);
        memcpy(ram + LIST + 16 * n, words, 16);
        done += part;
    }
    put(block, get(block) | 1);
    assert(!(get(block + 0xc) & 0x3c)); /* neither slot is busy */
    put(block + 4 + 4 * slot, LIST);
    assert(put(block + TSP_DMA_ENABLE, get(block + TSP_DMA_ENABLE) | 0x20 << slot));
    put(block, get(block) | 2);
    assert(!tsp_dma_pending(bus, port)); /* started, no valid list yet */
    put(block, get(block) | 0x10 << slot);
    return get(block + TSP_DMA_EVENTS);
}

static void acknowledge(unsigned port, uint32_t events)
{
    uint32_t block = TSP_DMA + 0x100 * port;
    assert(get(block + TSP_DMA_EVENTS) == events && tsp_dma_pending(bus, port));
    assert(put(block + TSP_DMA_CLEAR, events));
    assert(!get(block + TSP_DMA_EVENTS) && !tsp_dma_pending(bus, port));
    assert(get(block) == 1); /* only the enable bit stays */
}

static uint32_t used(unsigned ring)
{
    uint32_t write = get(stream(ring)), read = get(stream(ring) + 4);
    assert(get(stream(ring) + 20) == write);
    return ((write - read) & TSP_ADDRESS) % RING;
}

static void playback(void)
{
    uint8_t *p = ram + SOURCE;
    for (unsigned i = 0; i < STREAM_COUNT; i++) {
        reset_ring(i);
    }
    channel(0, 0x100, 0, 2); /* video */
    channel(1, 0x101, 0, 1); /* audio */
    channel(2, 0x102, 1, 3); /* the other port */
    channel(3, 0x103, 0, 0);
    put(TSP_MEMORY + CHANNELS + 12 * 3, 0x160000 | 0x103); /* disabled again */

    /* The tail of an earlier PES packet, a null packet, one packet of each
     * kind that carries nothing here, then two streams side by side. */
    unsigned n = 0;
    packet(p + 188 * n++, 0x100, NEXT, 1, 0);
    packet(p + 188 * n++, 0x1fff, BEGIN, 2, 0);
    unsigned video = packet(p + 188 * n++, 0x100, BEGIN, 3, 0);
    unsigned audio = packet(p + 188 * n++, 0x101, BEGIN | 0x20, 4, 7);
    packet(p + 188 * n++, 0x102, BEGIN, 5, 0);
    packet(p + 188 * n++, 0x103, BEGIN, 6, 0);
    packet(p + 188 * n++, 0x100, NEXT | 0x80, 7, 0);   /* scrambled */
    packet(p + 188 * n++, 0x100, NEXT | 0x8000, 8, 0); /* transport error */
    packet(p + 188 * n++, 0x100, 0x20, 9, 20);         /* no payload */
    packet(p + 188 * n++, 0x100, PADDED, 10, 230);     /* impossible length */
    video += packet(p + 188 * n++, 0x100, PADDED, 11, 182);
    assert(video == 184 + 1 && audio == 176);

    assert(transfer(0, 0, SOURCE, 188 * n, 1000) == 0x20);
    assert(!tsp_dma_pending(bus, 1));
    acknowledge(0, 0x20);
    assert(used(2) == video && used(1) == audio && !used(3) && !used(0));
    assert(!memcmp(ram + RINGS + 2 * RING, p + 188 * 2 + 4, 184));
    assert(ram[RINGS + 2 * RING + 184] == p[188 * 11 - 1]);
    assert(!memcmp(ram + RINGS + RING, p + 188 * 3 + 12, audio));

    /* Slot B and the second port. A packet split between two transfers
     * arrives with the second. */
    assert(transfer(1, 1, SOURCE + 188 * 4, 100, 100) == 0x40);
    assert(!used(3));
    acknowledge(1, 0x40);
    assert(transfer(1, 0, SOURCE + 188 * 4 + 100, 88, 7) == 0x20);
    assert(used(3) == 184 && !memcmp(ram + RINGS + 3 * RING, p + 188 * 4 + 4, 184));
    acknowledge(1, 0x20);

    /* After a PID change the channel waits for a new PES packet. */
    command(TSP_PID_CHANGE);
    packet(p, 0x100, NEXT, 20, 0);
    assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
    acknowledge(0, 0x20);
    assert(used(2) == video);
}

/* Garbage and a stray sync byte cost no complete packet that follows. */
static void resync(void)
{
    uint8_t *p = ram + SOURCE;
    reset_ring(2);
    memset(p, 0, 500);
    p[60] = 0x47;
    packet(p + 300, 0x100, BEGIN, 1, 0);
    packet(p + 488, 0x100, NEXT, 2, 0);
    packet(p + 676, 0x100, NEXT, 3, 0);
    assert(transfer(0, 0, SOURCE, 864, 64) == 0x20);
    acknowledge(0, 0x20);
    assert(used(2) == 3 * 184 && !tsp.fill[0]);

    /* With time stamps each packet is four bytes longer. */
    reset_ring(2);
    put(TSP_PORT_MODE, 0x40193);
    for (unsigned i = 0; i < 5; i++) {
        memset(p + 192 * i, 0x47, 4);
        packet(p + 192 * i + 4, 0x100, i ? NEXT : BEGIN, 30 + i, 0);
    }
    assert(transfer(0, 0, SOURCE, 192 * 5, 0x10000) == 0x20);
    acknowledge(0, 0x20);
    assert(used(2) == 5 * 184 && !tsp.fill[0]);
    for (unsigned i = 0; i < 5; i++) {
        assert(!memcmp(ram + RINGS + 2 * RING + 184 * i, p + 192 * i + 8, 184));
    }

    /* Shrinking the packets drops a partial one that no longer fits. */
    assert(transfer(0, 0, SOURCE, 190, 190) == 0x20);
    acknowledge(0, 0x20);
    put(TSP_PORT_MODE, 0x40183);
    packet(p, 0x100, NEXT, 40, 0);
    assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
    acknowledge(0, 0x20);
    assert(used(2) == 6 * 184);
}

/* Fill and empty a ring often enough to pass its end several times. */
static void wrap(void)
{
    uint8_t *p = ram + SOURCE, expected[184];
    uint32_t start = RINGS + 2 * RING, end = start + RING;
    unsigned wraps = 0;
    reset_ring(2);
    for (unsigned i = 0; i < 400; i++) {
        uint32_t before = get(stream(2));
        packet(p, 0x100, i ? NEXT : BEGIN, i, 0);
        memcpy(expected, p + 4, 184);
        assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
        acknowledge(0, 0x20);
        uint32_t head = before & TSP_ADDRESS, write = get(stream(2));
        for (unsigned k = 0; k < 184; k++) {
            assert(ram[start + (head - start + k) % RING] == expected[k]);
        }
        wraps += (write & TSP_ADDRESS) < head;
        assert(write >> 30 == wraps % 4 && (write & TSP_ADDRESS) < end);
        assert(used(2) == 184);
        put(stream(2) + 4, write); /* the reader takes everything */
    }
    assert(wraps == 400 * 184 / RING);

    /* Data that ends the ring exactly: write returns to the start, and the
     * player may leave its read pointer at the end. */
    reset_ring(2);
    sx7_put(bus, stream(2), 4, end - 184);
    sx7_put(bus, stream(2) + 4, 4, end - 184);
    assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
    acknowledge(0, 0x20);
    assert(get(stream(2)) == (0x40000000 | start) && used(2) == 184);
    sx7_put(bus, stream(2) + 4, 4, end);
    assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
    acknowledge(0, 0x20);
    assert(get(stream(2)) == (0x40000000 | (start + 184)));
}

/* A full ring loses whole packets and resumes at the next PES packet. */
static void overflow(void)
{
    uint8_t *p = ram + SOURCE;
    uint32_t start = RINGS + 2 * RING;
    unsigned fit = (RING - 1) / 184;
    reset_ring(2);
    for (unsigned i = 0; i < 100; i++) {
        packet(p + 188 * i, 0x100, i ? NEXT : BEGIN, i, 0);
    }
    assert(transfer(0, 0, SOURCE, 18800, 18800) == 0x20);
    acknowledge(0, 0x20);
    assert(used(2) == fit * 184 && !tsp.started[0]);
    assert(!memcmp(ram + start + 184 * (fit - 1), p + 188 * (fit - 1) + 4, 184));

    put(stream(2) + 4, get(stream(2)));
    assert(transfer(0, 0, SOURCE + 188, 188, 188) == 0x20);
    acknowledge(0, 0x20);
    assert(!used(2));
    assert(transfer(0, 0, SOURCE, 376, 376) == 0x20);
    acknowledge(0, 0x20);
    assert(used(2) == 368);

    /* Equal pointers with one more wrap on the write side mean full. */
    sx7_put(bus, stream(2) + 4, 4, start + 368);
    sx7_put(bus, stream(2), 4, 0x40000000 | (start + 368));
    assert(!tsp_append(bus, ram, stream(2), p, 1));
    sx7_put(bus, stream(2), 4, 0x80000000 | (start + 368));
    assert(tsp_append(bus, ram, stream(2), p, 1));

    /* A wrapped write pointer stops short of the read pointer. */
    sx7_put(bus, stream(2) + 4, 4, start + 200);
    sx7_put(bus, stream(2), 4, 0x40000000 | (start + 100));
    assert(!tsp_append(bus, ram, stream(2), p, 100));
    assert(tsp_append(bus, ram, stream(2), p, 99));

    /* A descriptor that makes no sense takes nothing. */
    const uint32_t broken[][4] = {
        {start, start, start, start},
        {start, start, start, 0x40000000},
        {start - 4, start, start, start + RING},
        {start + RING, start, start, start + RING},
        {start, start + RING + 4, start, start + RING},
        {start, start - 4, start, start + RING},
    };
    for (unsigned i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        memcpy(bus + STREAMS + 80, broken[i], 16);
        assert(!tsp_append(bus, ram, stream(2), p, 1));
    }
}

/* Channels that the two tables describe differently get nothing. */
static void routing(void)
{
    uint8_t *p = ram + SOURCE;
    uint32_t entry = TSP_MEMORY + CHANNELS, router = get(TSP_ROUTER), flags = get(entry);
    const uint32_t changes[][2] = {
        {router & ~TSP_ENABLED, flags},
        {router & ~TSP_FROM_DMA, flags},
        {router | 0x100000, flags},
        {router ^ 1, flags},
        {router, flags & ~TSP_ENABLED},
        {router, flags & ~TSP_KEEP_PES},  /* bare stream */
        {router, flags ^ 0x300000},       /* sections */
        {router, flags | 0x300000},       /* transport buffer */
    };
    packet(p, 0x100, BEGIN, 1, 0);
    reset_ring(2);
    for (unsigned i = 0; i < sizeof(changes) / sizeof(changes[0]); i++) {
        put(TSP_ROUTER, changes[i][0]);
        put(entry, changes[i][1]);
        assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
        acknowledge(0, 0x20);
        assert(!used(2));
    }
    put(TSP_ROUTER, router);
    put(entry, flags);
    memcpy(bus + STREAMS + 40 * STREAM_COUNT, bus + STREAMS + 80, 40);
    put(entry + 4, STREAM_COUNT); /* no such ring, whatever follows the table */
    assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
    acknowledge(0, 0x20);
    assert(!used(STREAM_COUNT));
    put(entry + 4, 2);
    assert(transfer(0, 0, SOURCE, 188, 188) == 0x20);
    acknowledge(0, 0x20);
    assert(used(2) == 184);
}

static void lists(void)
{
    uint32_t block = TSP_DMA, words[4];
    const uint32_t broken[][4] = {
        {SOURCE, 0, 187, 0xb2},         /* memory to memory */
        {SOURCE, 0, 187, 0xba},         /* port to memory */
        {0x3fffff80, 0, 187, 0xb6},     /* leaves the first GiB */
        {0x80000000, 0, 187, 0xb6},
    };
    for (unsigned i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        memcpy(ram + LIST, broken[i], 16);
        put(block, get(block) | 2);
        put(block, get(block) | 0x10);
        assert(get(block) == 1 && !get(block + TSP_DMA_EVENTS));
    }
    put(block + 4, 0x3ffffff4);
    put(block, 0x13);
    assert(get(block) == 1 && !get(block + TSP_DMA_EVENTS));

    /* No last entry within the driver's limit. */
    words[0] = SOURCE;
    words[1] = 0;
    words[2] = 0;
    words[3] = 0x86;
    for (unsigned i = 0; i < TSP_MAX_LIST + 1; i++) {
        words[3] = i == TSP_MAX_LIST ? 0xb6 : 0x86;
        memcpy(ram + LIST + 16 * i, words, 16);
    }
    put(block + 4, LIST);
    put(block, 0x13);
    assert(!get(block + TSP_DMA_EVENTS));
    put(block + 4, LIST + 16);
    put(block, 0x13);
    acknowledge(0, 0x20);

    /* A disabled port keeps its request. A masked event raises no line. */
    put(block, 0x12);
    assert(get(block) == 0x12 && !get(block + TSP_DMA_EVENTS));
    put(block + TSP_DMA_ENABLE, 0);
    put(block, 0x13);
    assert(get(block + TSP_DMA_EVENTS) == 0x20 && !tsp_dma_pending(bus, 0));
    assert(put(block + TSP_DMA_ENABLE, 0x20) && tsp_dma_pending(bus, 0));
    acknowledge(0, 0x20);

    /* Stop reports itself although nothing is running. */
    put(block + TSP_DMA_ENABLE, 0x26);
    put(block, get(block) | 8);
    acknowledge(0, 2);
}

int main(void)
{
    handshake();
    commands();
    playback();
    resync();
    wrap();
    overflow();
    routing();
    lists();
    return 0;
}
