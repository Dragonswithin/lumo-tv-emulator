/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The optical socket in hardware/lumo-spdif.h, driven through the outputs of
 * hardware/lumo-audio.h: IEC 61937 bursts and their loss, PCM with its own
 * volume and level, the registers that choose a transmitter or mute the
 * socket, the gate of the HDMI return channel, and the delay lines of
 * hardware/lumo-delay.h before both copies. The rings are filled the way the
 * stock firmware's driver lays them out, with made-up payloads. No QEMU or firmware is involved. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define BUS  0x11002000u
#define RAM  0x400000u
#define CORE 0x100000u /* the ring of output 4 */
#define PCM  0x200000u /* the ring of output 1 */

static uint8_t bus[0x5000], mute[4], gate[4];

static uint8_t *cell(uint8_t *base, uint32_t reg, unsigned size)
{
    assert(base == bus);
    if (reg == 0x1500ee14) {
        assert(size == 2);
        return mute;
    }
    if (reg == 0x19c000a7) {
        assert(size == 1);
        return gate;
    }
    assert(size == 4 && !(reg & 3) && reg - BUS < sizeof(bus));
    return bus + (reg - BUS);
}

static uint32_t sx7_get(uint8_t *base, uint32_t reg, unsigned size)
{
    uint32_t word = 0;
    memcpy(&word, cell(base, reg, size), size);
    return word;
}

static void sx7_put(uint8_t *base, uint32_t reg, unsigned size, uint32_t word)
{
    memcpy(cell(base, reg, size), &word, size);
}

#include "../hardware/lumo-audio.h"

static SX7AudioOut audio;
static uint16_t processor[65536];
static uint8_t *ram, *page;
static int64_t now;

static void put(uint32_t reg, uint32_t value)
{
    sx7_put(bus, reg, 4, value);
    aud_write(&audio, bus, reg, value);
}

static uint32_t report(unsigned word)
{
    return ((const uint32_t *)(page + SPD_PAGE))[word];
}

/* Frame number n on the wire, left word in the low half. */
static uint32_t wire(uint32_t n)
{
    return ((const uint32_t *)(page + SPD_RING))[n % SND_FRAMES];
}

static void reset(unsigned transmitter)
{
    memset(bus, 0, sizeof(bus));
    memset(mute, 0, sizeof(mute));
    memset(processor, 0, sizeof(processor));
    memset(ram, 0, RAM);
    memset(page, 0, 1u << 20);
    audio = (SX7AudioOut){.sound = {.ram = ram, .page = page},
                          .optical = {.ram = ram, .page = page, .processor = processor}};
    now = 0;
    processor[0x0003] = 0x8000 | transmitter << 8;
    processor[0x800c] = 0x00c0;
}

static void start(unsigned n, uint32_t ring, uint32_t bytes, unsigned rate, unsigned frames)
{
    uint32_t base = aud_stream(n);
    put(base + AUD_START, ring >> 4);
    put(base + AUD_END, (ring + bytes - 1) >> 4);
    put(base + AUD_CONFIG, 2 << 14 | 4 << 8);
    put(base + AUD_FLUSH, 1);
    put(base + AUD_FLUSH, 0);
    put(base + AUD_TRIGGER, 1);
    if (n == 3) {
        put(0x11002068, (324000000ull * 32768 + rate / 2) / rate);
    } else {
        put(aud_config(n) - 4, (324000000ull * 65536 + rate / 2) / rate);
    }
    put(aud_config(n), AUD_RUN | AUD_LOAD | frames);
}

/* Uneven polls split preambles between two of them sooner or later. */
static void play(int64_t ns)
{
    for (int64_t end = now + ns; now < end;) {
        now = now + 271828 < end ? now + 271828 : end;
        aud_tick(&audio, bus, now);
        aud_report(&audio, bus);
    }
}

/* The firmware's burst: preamble, a payload that no other word equals, then
 * zeros. Each 16-bit word takes the low half of 32 bits. */
static uint16_t payload(unsigned burst, unsigned word)
{
    return 0x8000 | burst << 13 | word;
}

static uint32_t fill(uint16_t type, uint16_t length, unsigned words, unsigned period)
{
    uint32_t *out = (uint32_t *)(ram + CORE);
    for (unsigned burst = 0; burst < 4; ++burst, out += 2 * period) {
        const uint16_t head[] = {0xf872, 0x4e1f, type, length};
        for (unsigned i = 0; i < 4 + words; ++i) {
            out[i] = i < 4 ? head[i] : payload(burst, i);
        }
    }
    return 4 * period * 8;
}

static const struct { uint16_t type, length; unsigned words, period, rate; } formats[] = {
    {0x0001, 14336, 896, 1536, 48000},  /* AC-3 at 448 kbit/s */
    {0x000b, 8048, 503, 512, 48000},    /* DTS, 512 samples */
    {0x000c, 16096, 1006, 1024, 48000}, /* DTS, 1024 samples */
    {0x0015, 1536, 768, 6144, 192000},  /* E-AC-3, length in bytes */
    {0x0001, 11200, 700, 1536, 44100},
};

static void check_bursts(void)
{
    for (unsigned f = 0; f < sizeof(formats) / sizeof(*formats); ++f) {
        unsigned period = formats[f].period, rate = formats[f].rate;
        reset(SPD_AV);
        uint32_t bytes = fill(formats[f].type, formats[f].length, formats[f].words, period);
        put(SPD_CSBITS, 0x60260040);
        processor[0x0059] = processor[0x005a] = 0x8000; /* the PCM volume has no say here */
        start(3, CORE, bytes, rate, period);
        play(100000000);
        uint32_t sent = report(SPD_COUNT);
        assert(sent >= rate / 10 - 1 && sent <= rate / 10 + 1);
        assert(report(SPD_RATE) == rate && report(SPD_CORE) == rate && !report(SPD_PCM));
        assert(report(SPD_STATE) == (SPD_AV | SPD_PRESENT) && report(SPD_STATUS) == 0x60260040);
        assert(report(SPD_PATH) == 0x8600 && report(SPD_FORM) == 0xc0 && !report(SPD_PEAKS));
        assert(report(SPD_BURST) == (formats[f].type | (uint32_t)formats[f].length << 16));
        assert(report(SPD_BURSTS) == (sent - 2) / period + 1 && report(SPD_PERIOD) == period);
        for (uint32_t n = 0; n < sent; ++n) {
            uint32_t both[2];
            memcpy(both, ram + CORE + n % (4 * period) * 8, 8);
            assert(wire(n) == (both[0] | both[1] << 16));
        }
        assert(!((const uint32_t *)(page + SND_PAGE))[1]); /* the speakers hear nothing */
    }
}

static void check_loss(void)
{
    /* The driver fills the ring with zeros when no frame is left. */
    reset(SPD_AV);
    uint32_t bytes = fill(1, 14336, 896, 1536);
    start(3, CORE, bytes, 48000, 1536);
    play(70000000); /* 3360 frames, the third burst began at 3072 */
    assert(report(SPD_BURSTS) == 3 && report(SPD_PERIOD) == 1536);
    memset(ram + CORE, 0, bytes);
    play(160000000); /* 11040 frames */
    assert(report(SPD_BURST) && report(SPD_PERIOD) == 1536);
    play(10000000);
    assert(!report(SPD_BURST) && !report(SPD_PERIOD) && report(SPD_BURSTS) == 3);
    assert(report(SPD_CORE) == 48000);

    /* A new burst counts at once. Its period needs a second one. */
    fill(0x0b, 8048, 503, 1536);
    audio.stream[3].position = 0;
    play(1000000);
    assert(report(SPD_BURST) == (0x0b | 8048u << 16) && !report(SPD_PERIOD));
    play(32000000);
    assert(report(SPD_PERIOD) == 1536 && report(SPD_BURSTS) == 5);

    /* An output that stops, runs out of frames or loses its ring forgets
     * its burst and leaves the wire alone. */
    for (unsigned i = 0; i < 3; ++i) {
        start(3, CORE, bytes, 48000, 1536);
        play(5000000);
        assert(report(SPD_BURST) && report(SPD_CORE) == 48000);
        if (i == 1) {
            put(aud_config(3), AUD_RUN); /* counts from the end of this burst */
            play(30000000);
        } else {
            put(i ? aud_stream(3) + AUD_FLUSH : aud_config(3), i ? 1 : 0);
        }
        uint32_t sent = report(SPD_COUNT);
        play(5000000);
        assert(!report(SPD_BURST) && !report(SPD_CORE) && report(SPD_COUNT) == sent);
    }
}

static void tone(void)
{
    /* Left-justified 32-bit samples whose low half must not matter. The
     * loudest pair comes once in 8 ms. */
    int32_t *out = (int32_t *)(ram + PCM);
    for (unsigned i = 0; i < 384; ++i) {
        out[2 * i] = (int32_t)((uint32_t)(i == 7 ? -32768 : (int)i * 80) << 16 | 0x5555);
        out[2 * i + 1] = (int32_t)((uint32_t)(i == 9 ? 30000 : i == 11 ? -30000 : -(int)i) << 16 | 0xaaaa);
    }
}

static int16_t side(uint32_t frame, unsigned k)
{
    return frame >> 16 * k;
}

/* The socket can have another output than the speakers. Output 2 plays a
 * constant here, and the route decides which of the two leaves the socket. */
static void check_route(void)
{
    for (unsigned second = 0; second < 2; ++second) {
        reset(SPD_OWN);
        tone();
        for (unsigned i = 0; i < 480; ++i) {
            ((uint32_t *)(ram + CORE))[2 * i] = 0x11110000;
            ((uint32_t *)(ram + CORE))[2 * i + 1] = 0x22220000;
        }
        processor[SND_ROUTE] = 0x2e2f;
        processor[0x0036] = 0x6263;
        processor[0x8052] = 0x3a;
        processor[SPD_ROUTE] = 0xaeaf;
        processor[0x004d] = 0x696a;
        processor[0x8059] = second ? 0x42 : 0x3a;
        start(0, PCM, 384 * 8, 48000, 480);
        start(1, CORE, 480 * 8, 44100, 480);
        play(50000000);
        assert(report(SPD_RATE) == (second ? 44100 : 48000) && report(SPD_PCM) == report(SPD_RATE));
        assert((wire(100) == 0x22221111) == second && report(SPD_COUNT) > 1000);
        assert(((const uint32_t *)(page + SND_PAGE))[1] >= 2399); /* the speakers keep output 1 */
    }
}

static void check_pcm(void)
{
    static const struct { uint16_t volume[2]; double factor[2]; int gain[2]; uint32_t peaks; } levels[] = {
        {{0, 0x003f}, {1, 1}, {0, 0}, 0x8000 | 30000u << 16},
        {{0xec00, 0xfa00}, {.1, .50119}, {-80, -24}, 3277 | 15036u << 16},
        {{0x8000, 0x0c00}, {0, 3.98107}, {-512, 48}, 0x8000u << 16}, /* silent and too loud */
    };
    for (unsigned v = 0; v < 3; ++v) {
        reset(SPD_OWN);
        tone();
        processor[0x000d] = 0xaeaf;
        processor[0x800d] = 0x0026;
        processor[0x0059] = levels[v].volume[0];
        processor[0x005a] = levels[v].volume[1];
        start(0, PCM, 384 * 8, 44100, 480);
        start(3, CORE, fill(1, 14336, 896, 1536), 48000, 1536);
        play(100000000);
        uint32_t sent = report(SPD_COUNT);
        assert(sent == ((const uint32_t *)(page + SND_PAGE))[1] && sent >= 4409 && sent <= 4411);
        assert(report(SPD_RATE) == 44100 && report(SPD_PATH) == 0xaeaf8300);
        assert(report(SPD_STATE) == (SPD_OWN | SPD_PRESENT));
        assert(report(SPD_PCM) == 44100 && report(SPD_CORE) == 48000);
        assert(report(SPD_FORM) == 0x2600c0 && report(SPD_PEAKS) == levels[v].peaks);
        assert(side(report(SPD_GAINS), 0) == levels[v].gain[0] && side(report(SPD_GAINS), 1) == levels[v].gain[1]);
        for (uint32_t n = 0; n < sent; ++n) {
            for (unsigned k = 0; k < 2; ++k) {
                int16_t sample;
                memcpy(&sample, ram + PCM + n % 384 * 8 + 4 * k + 2, 2);
                double want = sample * levels[v].factor[k];
                want = want > 32767 ? 32767 : want < -32768 ? -32768 : want;
                assert(fabs(side(wire(n), k) - want) < 1);
            }
        }
        /* The bursts of output 4 are known, but do not reach the wire. */
        assert(report(SPD_BURSTS) == 4 && report(SPD_BURST) == (1 | 14336u << 16) && !wire(sent));
    }

    /* The level follows the sound. A stopped output has none, and neither
     * does a socket that sends something else. */
    int64_t window = SPD_WINDOW * 1000000000ll / 44100;
    memset(ram + PCM, 0, 384 * 8);
    play(2 * window);
    assert(report(SPD_PCM) == 44100 && !report(SPD_PEAKS));
    tone();
    for (unsigned i = 0; i < 2; ++i) {
        processor[0x0003] = SPD_OWN << 8;
        play(2 * window);
        assert(report(SPD_PEAKS));
        processor[0x0003] = SPD_AV << 8;
        play(1000000);
        assert(!report(SPD_PEAKS));
    }
    processor[0x0003] = SPD_OWN << 8;
    play(2 * window);
    put(aud_stream(0) + AUD_FLUSH, 1);
    play(1000000);
    assert(report(SPD_STATE) == (SPD_OWN | SPD_PRESENT) && !report(SPD_PCM) && !report(SPD_PEAKS));
}

static void check_socket(void)
{
    reset(SPD_OWN);
    tone();
    start(0, PCM, 384 * 8, 48000, 480);
    start(3, CORE, fill(1, 14336, 896, 1536), 48000, 1536);
    play(10000000);
    uint32_t sent = report(SPD_COUNT);
    assert(sent >= 479 && sent <= 480);

    /* Muted, disabled, or connected to a transmitter that is not modeled. */
    static const struct { uint16_t select, control; uint8_t mute; uint32_t state; } dark[] = {
        {0x0300, 0x80, 1, SPD_MUTED}, {0x0600, 0x80, 1, SPD_MUTED}, {0x0300, 0x40, 0, 0},
        {0, 0x80, 0, 0}, {0x0700, 0x80, 0, 7}, {0x0b00, 0x80, 0, 11},
    };
    for (unsigned i = 0; i < 6; ++i) {
        processor[0x0003] = dark[i].select;
        processor[0x800c] = dark[i].control;
        mute[0] = dark[i].mute;
        play(1000000);
        assert(report(SPD_COUNT) == sent);
        assert(report(SPD_STATE) == (dark[i].state | SPD_PRESENT) && report(SPD_PCM) == 48000);
    }

    /* The next transmitter goes on in the same ring at its own rate. The
     * enable bit does not concern the AV core's. */
    processor[0x0003] = 0x0600;
    processor[0x800c] = 0;
    put(0x11002068, 324000000ull * 32768 / 192000);
    play(1000000);
    assert(report(SPD_COUNT) >= sent + 191 && report(SPD_COUNT) <= sent + 193);
    assert(report(SPD_RATE) == 192000 && report(SPD_STATE) == (SPD_AV | SPD_PRESENT));

    /* The gate of the HDMI return channel, and no other bit. */
    for (unsigned i = 0; i < 4; ++i) {
        sx7_put(bus, SPD_GATE, 1, i);
        play(1000000);
        assert(report(SPD_STATE) == (SPD_AV | SPD_PRESENT | (i & 1 ? SPD_RETURN : 0)));
    }

    /* The count goes on past 2^32. The ring's length divides that. */
    ((uint32_t *)(page + SPD_PAGE))[SPD_COUNT] = 0xffffffff;
    aud_read_ring(&audio, bus, 3, 2);
    assert(report(SPD_COUNT) == 1);

    /* No page, and a ring that the host does not see. */
    SX7Spdif none = {.ram = ram, .processor = processor};
    SX7AudioRun run = {.start = 0xffffff0, .ring = 64, .frames = 4, .rate = 48000, .channels = 2, .bytes = 4};
    spd_play(&none, bus, SPD_AV, &run);
    spd_report(&none, bus, 48000, 48000);
    spd_play(&audio.optical, bus, SPD_AV, &run);
    assert(report(SPD_COUNT) == 1);
}

/* Every 8-byte frame of the ring holds its own number from 1 up. */
static void check_delay(void)
{
    reset(SPD_OWN);
    for (uint32_t i = 0; i < 16384; ++i) {
        uint32_t frame[2] = {(i + 1) << 16, (i + 1) << 16};
        memcpy(ram + PCM + 8 * i, frame, 8);
    }
    processor[SND_ROUTE] = 0x2e2f;
    processor[SPD_ROUTE] = 0xaeaf;
    processor[DLY_MODE] = 0x8488;
    put(DLY_CONTROL, 0xf0000000);
    put(DLY_LENGTH(0), 100);
    put(DLY_LENGTH(1), 2438); /* 50 ms */
    start(0, PCM, 16384 * 8, 48000, 480);
    play(100000000);
    const uint32_t *head = (const uint32_t *)(page + SND_PAGE), *ring = (const uint32_t *)(page + SND_RING);
    uint32_t sent = report(SPD_COUNT);
    assert(sent >= 4799 && head[SND_COUNT] == sent && head[SND_DELAY] == 98 && report(SPD_DELAY) == 2400);
    for (uint32_t n = 0; n < sent; ++n) {
        assert((ring[n] & 0xffff) == (n < 98 ? 0 : n - 97));
        assert((wire(n) & 0xffff) == (n < 2400 ? 0 : n - 2399));
    }

    /* A trimmed clock keeps the delay. A new length starts with silence. */
    put(aud_config(0) - 4, 324000000ull * 65536 / 48004);
    play(1000000);
    assert(report(SPD_DELAY) == 2400 && wire(report(SPD_COUNT) - 1));
    uint32_t from = report(SPD_COUNT);
    put(DLY_LENGTH(1), 4876);
    play(110000000);
    assert(report(SPD_DELAY) == 4800 && !wire(from) && !wire(from + 4799) && wire(from + 4800));

    /* So does PCM after compressed sound from HDMI, even a single frame. */
    processor[0x0003] = 4 << 8;
    from = report(SPD_COUNT);
    spd_pass(&audio.optical, bus, 0xf872, 0x4e1f);
    assert(report(SPD_COUNT) == from + 1 && wire(from) == 0x4e1ff872);
    processor[0x0003] = SPD_OWN << 8;
    play(110000000);
    for (uint32_t n = 1; n <= 4800; ++n) {
        assert(!wire(from + n));
    }
    assert(report(SPD_DELAY) == 4800 && wire(from + 4801));

    /* A stopped line, a disabled unit, and a route around the line. */
    for (unsigned i = 0; i < 3; ++i) {
        put(DLY_CONTROL, i ? 0xf0000000 : 0xc0000000);
        processor[DLY_MODE] = i == 1 ? 0 : 0x8488;
        processor[SPD_ROUTE] = i == 2 ? 0x696a : 0xaeaf;
        play(1000000);
        assert(!report(SPD_DELAY) && wire(report(SPD_COUNT) - 1));
    }
    assert(dly_line(0x35) == 0 && dly_line(0x36) == DLY_LINES && dly_line(0xad) == DLY_LINES);
    assert(dly_line(0xb1) == 2 && dly_line(0xb3) == 3 && dly_line(0xb4) == DLY_LINES);

    /* The published registers carry their numbers. */
    snd_report(&audio.sound, bus, processor);
    assert(head[SND_STAGES] == sizeof(snd_stages) / 2 && head[SND_STAGE] == 0x00202e2f);
    assert(head[SND_LINES] == 0xf0000000 && head[SND_LINES + 2] == 4876);
}

int main(void)
{
    ram = calloc(1, RAM);
    page = calloc(1, 1u << 20);
    assert(ram && page);
    check_bursts();
    check_loss();
    check_pcm();
    check_route();
    check_socket();
    check_delay();
    free(ram);
    free(page);
    return 0;
}
