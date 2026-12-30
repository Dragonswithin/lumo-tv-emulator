/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sample rates, burst lengths, ring pointer, both interrupt words and the
 * error word of the audio output in hardware/lumo-audio.h, the host's copy
 * of its samples and volume in hardware/lumo-sound.h, and format detection,
 * routing, ring and tone of the HDMI capture in hardware/lumo-audio-in.h,
 * with its compressed bursts from hardware/lumo-coded.h, and the
 * gains of the tone control in hardware/lumo-tone.h and of the effects in
 * hardware/lumo-srs.h.
 * Register contents and samples are made up. No QEMU or firmware is
 * involved. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t bus[0x5000], video[0x1000];

static uint8_t *cell(uint8_t *base, uint32_t reg, unsigned size)
{
    uint32_t first = base == bus ? 0x11002000 : 0x6000;
    uint32_t bytes = base == bus ? sizeof(bus) : sizeof(video);
    assert((base == bus || base == video) && size == 4 && !(reg & 3) && reg - first < bytes);
    return base + (reg - first);
}

static uint32_t sx7_get(uint8_t *base, uint32_t reg, unsigned size)
{
    uint32_t word;
    memcpy(&word, cell(base, reg, size), 4);
    return word;
}

static void sx7_put(uint8_t *base, uint32_t reg, unsigned size, uint32_t word)
{
    memcpy(cell(base, reg, size), &word, 4);
}

#include "../hardware/lumo-audio-in.h"

static SX7AudioOut audio;
static SX7AudioIn heard;
static uint16_t processor[65536];

static bool put(uint32_t reg, uint32_t value)
{
    sx7_put(bus, reg, 4, value);
    if (heard.processor) {
        ain_write(&heard, bus, reg, value);
    }
    return aud_write(&audio, bus, reg, value);
}

static uint32_t get(uint32_t reg)
{
    return sx7_get(bus, reg, 4);
}

/* The firmware's order: ring, interrupts, flush, trigger, clock, burst. */
static void start(unsigned n, unsigned rate, unsigned channels, unsigned bytes, unsigned frames)
{
    uint32_t base = aud_stream(n);
    audio = (SX7AudioOut){0};
    memset(bus, 0, sizeof(bus));
    put(base + AUD_START, 0x965000);
    put(base + AUD_END, 0x9653ff); /* 16 KiB */
    put(base + AUD_LENGTH, 0x100);  /* 4 KiB */
    put(base + AUD_CONFIG, channels << 14 | bytes << 8);
    put(AUD_ENABLE, 1);
    put(AUD_BRIDGE_MASK, 0x400u << n);
    put(AUD_OUTPUT_MASK, aud_burst_bit(n));
    put(base + AUD_FLUSH, 1);
    put(base + AUD_FLUSH, 0);
    put(base + AUD_TRIGGER, 1);
    put(base + AUD_TRIGGER, 0);
    if (n < 3) {
        put(aud_config(n) - 4, (324000000ull * 65536 + rate / 2) / rate);
    } else {
        put(AUD_OUTPUT + 0x68, ((324000000ull * 32768 + rate / 2) / rate & ~0xffull) | 0x5a);
    }
    put(aud_config(n), AUD_RUN | AUD_LOAD | frames);
}

static void check_rates(void)
{
    static const unsigned rates[] = {8000, 32000, 44100, 48000, 96000, 192000};
    for (unsigned n = 0; n < AUD_STREAMS; ++n) {
        for (unsigned i = 0; i < sizeof(rates) / sizeof(*rates); ++i) {
            /* Uneven polls: no frame may be lost between them. */
            start(n, rates[i], 2, 2, 1024);
            uint64_t bursts = 0;
            for (int64_t now = 0; now < 1000000000;) {
                now += 199999;
                aud_tick(&audio, bus, now);
                if (audio.output) { /* the same length needs no new store */
                    ++bursts;
                    put(AUD_OUTPUT, audio.output);
                }
            }
            uint64_t frames = bursts * 1024 + 1024 - audio.stream[n].burst;
            assert(frames + 2 >= rates[i] && frames <= rates[i] + rates[i] / 4000 + 2);
            assert(audio.stream[n].position == frames * 4 % 16384);
        }
    }
}

static void check_interrupts(void)
{
    start(0, 48000, 2, 4, 512);
    assert(aud_pending(&audio, bus) == 0);
    /* 512 frames of 8 bytes reach the end of the burst and INTERRUPTLEN
     * at the same instant, 10.667 ms. */
    int64_t due = aud_deadline(&audio, bus, 0, 20000000);
    assert(due > 10666000 && due < 10667000);
    assert(aud_deadline(&audio, bus, 0, 5000000) == 5000000);
    assert(!aud_tick(&audio, bus, due - 10));
    assert(aud_tick(&audio, bus, due));
    assert(get(AUD_OUTPUT) == 0x40000 && get(AUD_BRIDGE_ST) == 0x400);
    assert(aud_pending(&audio, bus) == (1u << 23 | 1u << 25));
    assert(get(aud_stream(0) + AUD_READ) == 0x965100);

    /* A masked source stays in the status word without an interrupt. */
    assert(put(AUD_OUTPUT_MASK, 0));
    assert(aud_pending(&audio, bus) == 1u << 25);
    assert(put(AUD_ENABLE, 0));
    assert(!aud_pending(&audio, bus) && get(AUD_BRIDGE_ST) == 0x400);
    put(AUD_OUTPUT_MASK, 0x40000);
    put(AUD_ENABLE, 1);

    /* Only written ones clear, and a poll sets nothing twice. */
    assert(put(AUD_OUTPUT, 0x20000));
    assert(get(AUD_OUTPUT) == 0x40000);
    assert(put(AUD_OUTPUT, 0x40000) && put(AUD_BRIDGE_ST, 0x3fff));
    assert(!aud_pending(&audio, bus) && !get(AUD_OUTPUT) && !get(AUD_BRIDGE_ST));

    /* Clearing errors that never happened must not leave them set. */
    assert(aud_register(AUD_ERROR) && !put(AUD_ERROR, 0xffffffff) && !get(AUD_ERROR));
}

static void check_samples(void)
{
    static const struct { unsigned channels, bytes; } formats[] = {{2, 2}, {2, 4}, {1, 2}, {6, 3}};
    uint8_t *ram = calloc(1, 0x9654000), *page = calloc(1, 1u << 20);
    assert(ram && page);
    for (unsigned f = 0; f < 4; ++f) {
        unsigned channels = formats[f].channels, bytes = formats[f].bytes, width = channels * bytes;
        /* 16 KiB is not a whole number of 18-byte frames. */
        unsigned frames = 16384 / width;
        start(0, 44100, channels, bytes, 4096);
        audio.sound = (SX7Sound){.ram = ram, .page = page};
        memset(page, 0, 1u << 20);
        for (unsigned i = 0; i < 16384 / bytes; ++i) {
            uint16_t sample = i * 37 + 5;
            memcpy(ram + 0x9650000 + i * bytes + bytes - 2, &sample, 2);
        }
        aud_tick(&audio, bus, 10000000);
        aud_tick(&audio, bus, 20000000);
        const uint32_t *head = (const uint32_t *)(page + SND_PAGE);
        assert(head[0] == 44100 && (head[1] == 881 || head[1] == 882)); /* 20 ms */
        const uint16_t *copy = (const uint16_t *)(page + SND_RING);
        for (unsigned i = 0; i < head[1] && i < frames; ++i) {
            unsigned first = i * channels;
            assert(copy[2 * i] == (uint16_t)(first * 37 + 5));
            assert(copy[2 * i + 1] == (uint16_t)((first + (channels > 1)) * 37 + 5));
        }
        /* The copy wraps in its own ring. Other streams leave it alone. */
        ((uint32_t *)(page + SND_PAGE))[1] = 0xffffffff;
        aud_read_ring(&audio, bus, 0, 2);
        assert(head[1] == 1);
    }
    start(1, 48000, 2, 2, 4096);
    audio.sound = (SX7Sound){.ram = ram, .page = page};
    aud_tick(&audio, bus, 10000000);
    assert(((uint32_t *)(page + SND_PAGE))[1] == 1);
    /* An output with no page or a ring outside low RAM copies nothing. */
    SX7AudioRun run = {.ring = 64, .frames = 4, .rate = 48000, .channels = 2, .bytes = 2};
    snd_play(&(SX7Sound){.ram = ram}, &run, NULL, 0);
    run.channels = 0;
    snd_play(&audio.sound, &run, NULL, 0);
    run.channels = 2;
    run.start = 0xffffff0;
    snd_play(&audio.sound, &run, NULL, 0);
    assert(((uint32_t *)(page + SND_PAGE))[1] == 1);

    /* Volume 85 of 100 with the left speaker trimmed by 1 dB, then the
     * lowest setting. Bits below the gain do not matter. */
    static const struct { uint16_t volume, left, right; int16_t gain[2]; } settings[] = {
        {0, 0, 0, {0, 0}}, {0xfac0, 0xff00, 0x003f, {-25, -21}}, {0x8000, 0x0040, 0, {-511, -512}},
    };
    for (unsigned i = 0; i < 3; ++i) {
        processor[0x50] = settings[i].volume;
        processor[0x52] = settings[i].left;
        processor[0x53] = settings[i].right;
        snd_volume(&audio.sound, processor);
        snd_volume(&(SX7Sound){.ram = ram}, processor);
        assert(!memcmp(page + SND_PAGE + 8, settings[i].gain, 4));
    }
    free(ram);
    free(page);
}

static void check_bursts(void)
{
    /* With no new length the output repeats the old one: five bursts of
     * 10 ms, each with its interrupt, and the ring is read throughout.
     * The ring's own interrupt is off here. */
    start(1, 48000, 2, 2, 480);
    put(aud_stream(1) + AUD_LENGTH, 0);
    for (unsigned i = 1; i <= 5; ++i) {
        assert(!aud_tick(&audio, bus, i * 10000000 - 10000));
        assert(aud_tick(&audio, bus, i * 10000000 + 1));
        assert(audio.output == 0x20000 && audio.stream[1].position == i * 1920);
        put(AUD_OUTPUT, 0x20000);
    }
    /* A new length counts from the next burst, a loaded one at once. */
    aud_tick(&audio, bus, 55000000);
    put(aud_config(1), AUD_RUN | 960);
    assert(audio.stream[1].burst >= 239 && audio.stream[1].burst <= 241);
    assert(aud_tick(&audio, bus, 60000001) && audio.stream[1].burst == 960);
    put(AUD_OUTPUT, 0x20000);
    assert(!aud_tick(&audio, bus, 79990000) && aud_tick(&audio, bus, 80000001));
    put(AUD_OUTPUT, 0x20000);
    aud_tick(&audio, bus, 85000000);
    put(aud_config(1), AUD_RUN | AUD_LOAD | 96);
    assert(audio.stream[1].burst == 96);
    /* A zero length idles the output. The next burst runs in full. */
    put(aud_config(1), AUD_RUN);
    assert(aud_tick(&audio, bus, 90000000) && !audio.stream[1].burst);
    put(AUD_OUTPUT, 0x20000);
    uint32_t held = audio.stream[1].position;
    assert(!aud_tick(&audio, bus, 120000000) && audio.stream[1].position == held);
    assert(aud_deadline(&audio, bus, 120000000, 200000000) == 200000000);
    put(aud_config(1), AUD_RUN | 480);
    assert(!aud_tick(&audio, bus, 129990000));
    assert(aud_tick(&audio, bus, 130000001));
    assert(audio.stream[1].position == (held + 1920) % 16384);

    /* Pause holds the position and resuming continues from it. */
    start(2, 48000, 6, 3, 4800);
    aud_tick(&audio, bus, 10000000);
    held = audio.stream[2].position;
    assert(held >= 479 * 18 && held <= 480 * 18);
    put(aud_config(2), AUD_RUN | AUD_PAUSE | 4800);
    aud_tick(&audio, bus, 30000000);
    assert(audio.stream[2].position == held);
    put(aud_config(2), AUD_RUN | 4800);
    aud_tick(&audio, bus, 40000000);
    assert(audio.stream[2].position > held || audio.stream[2].position < 16384);
    assert(audio.stream[2].position != held);

    /* Without a trigger the clock still ends bursts but reads nothing. */
    start(0, 48000, 2, 2, 480);
    put(aud_stream(0) + AUD_FLUSH, 1);
    assert(aud_tick(&audio, bus, 10000001));
    assert(audio.output == 0x40000 && !audio.bridge && !audio.stream[0].position);
}

static void check_registers(void)
{
    start(3, 48000, 2, 2, 960);
    aud_tick(&audio, bus, 5000000);
    uint32_t pointer = get(aud_stream(3) + AUD_READ);
    assert(pointer > 0x965000);
    put(aud_stream(3) + AUD_READ, 0xdead);
    assert(get(aud_stream(3) + AUD_READ) == pointer);
    put(aud_stream(3) + AUD_FLUSH, 1);
    assert(get(aud_stream(3) + AUD_READ) == 0x965000);
    put(aud_config(3), 0);
    assert(!audio.stream[3].burst && !aud_tick(&audio, bus, 80000000));

    /* Unusable rings and formats read nothing and divide by nothing. */
    start(0, 48000, 2, 2, 480);
    put(aud_stream(0) + AUD_END, 0);
    aud_tick(&audio, bus, 5000000);
    start(0, 48000, 0, 0, 480);
    aud_tick(&audio, bus, 5000000);
    assert(!audio.stream[0].position);
    start(0, 48000, 2, 2, 480);
    put(aud_stream(0) + AUD_LENGTH, 0);
    aud_tick(&audio, bus, 5000000);
    assert(audio.stream[0].position && !audio.bridge);
    put(aud_config(0) - 4, 0);
    aud_tick(&audio, bus, 6000000);
    assert(aud_deadline(&audio, bus, 6000000, 7000000) == 7000000);

    assert(aud_register(AUD_OUTPUT) && aud_register(aud_stream(3) + AUD_READ));
    assert(aud_register(AUD_BRIDGE_ST) && !aud_register(AUD_BRIDGE + 0x100));
    assert(!aud_register(0x110ff000));
}

/* Ring, interrupts, flush, format, run: the firmware's order for PCM, which
 * it always takes from input 0. The ring holds 4 KiB, 1024 frames. LENGTH
 * is 1 KiB, 256 frames. */
#define RING 0x20000u

static void record(uint8_t *ram)
{
    audio = (SX7AudioOut){0};
    heard = (SX7AudioIn){.ram = ram, .processor = processor};
    memset(bus, 0, sizeof(bus));
    memset(processor, 0xff, sizeof(processor));
    memset(ram + RING - 16, 0xee, 4096 + 32);
    processor[0x0130] = 0x1617;
    put(0x11006100, RING >> 4);
    put(0x11006104, (RING >> 4) + 0xff);
    put(0x1100610c, 0x40);
    put(0x11006110, 0x2207);
    put(AUD_ENABLE, 1);
    put(AUD_BRIDGE_MASK, 0x10);
    put(AUD_OUTPUT_MASK, AIN_CHANGED);
    put(0x11006114, 1);
    put(0x11006114, 0);
    put(0x11002038, 0x3000);
    put(0x11002034, AUD_RUN);
}

static void check_detection(uint8_t *ram)
{
    /* No source: no lock, but the stream runs on with silence. */
    record(ram);
    assert(ain_tick(&heard, &audio, bus, 0, 10000000) && !audio.output && audio.bridge);
    assert(!get(AIN_STATUS) && !processor[0x800a] && processor[0x800a + 1] == 0xffff);
    assert(heard.position == 480 * 4 && ram[RING + 480 * 4] == 0xee);
    for (unsigned i = 0; i < 480 * 4; ++i) {
        assert(!ram[RING + i]);
    }

    /* Each channel gets the source that its half of the route names. The
     * component input's route is empty while HDMI stays locked, and one
     * HDMI path never carries the other's sound. */
    static const struct { uint8_t source; uint16_t route; int16_t left, right; } routes[] = {
        {0x16, 0x1617, 3547, 4096}, {0x16, 0x1716, 4096, 3547}, {0x16, 0x1616, 3547, 3547},
        {0x16, 0x0017, 0, 4096}, {0x16, 0x1518, 0, 0}, {0x16, 0, 0, 0}, {0x16, 0x3839, 0, 0},
        {0x38, 0x3839, 3547, 4096}, {0x38, 0x1617, 0, 0}, {0, 0x0001, 0, 0},
    };
    for (unsigned i = 0; i < 10; ++i) {
        record(ram);
        processor[0x0130] = routes[i].route;
        ain_tick(&heard, &audio, bus, routes[i].source, 10000000);
        int16_t frame[2];
        memcpy(frame, ram + RING + 20 * 4, 4); /* a sixth and a quarter of a period */
        assert(abs(frame[0] - routes[i].left) < 9 && abs(frame[1] - routes[i].right) < 9);
    }

    /* A source is reported once, in both places, and withdrawn once. */
    record(ram);
    put(AIN_CONTROL, 0);
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t sound = i ? 0 : 0x38;
        processor[0x0008] = 0x8000;
        int64_t start = 200000000 + 100000000 * i;
        assert(ain_tick(&heard, &audio, bus, sound, start));
        assert(get(AIN_STATUS) == (sound ? 0x2000200 : 0));
        assert(get(AUD_OUTPUT) == AIN_CHANGED && aud_pending(&audio, bus) == 1u << 23);
        put(AIN_STATUS, 0x3f); /* read only */
        assert(get(AIN_STATUS) == (sound ? 0x2000200 : 0));
        put(AUD_OUTPUT, AIN_CHANGED);
        assert(!ain_tick(&heard, &audio, bus, sound, start + 1000000) && !get(AUD_OUTPUT));
        assert(processor[0x800a] == (sound ? 0x80 : 0) && !processor[0x8006]);
    }

    /* Nothing reaches a stream that is stopped or takes packed data or
     * another sample width. */
    static const uint32_t cases[][3] = {
        {0, 0x3000, 0x2207}, {AUD_RUN, 0xb000, 0x2207}, {AUD_RUN, 0x3000, 0x2407}
    };
    for (unsigned i = 0; i < 3; ++i) {
        record(ram);
        put(AIN_CONTROL, cases[i][0]);
        put(AIN_FORMAT, cases[i][1]);
        put(AIN_STREAM + AUD_CONFIG, cases[i][2]);
        processor[0x0004] = processor[0x0008] = 0;
        ain_tick(&heard, &audio, bus, 0x16, 100000000);
        assert(!heard.position && ram[RING] == 0xee && !audio.bridge);
        assert(ain_deadline(&heard, bus, 200000000) == 200000000);
    }
    record(ram);
    put(AIN_STREAM + AUD_END, 0); /* no ring */
    ain_tick(&heard, &audio, bus, 0x16, 100000000);
    assert(!heard.position && ram[RING] == 0xee);
}

static void check_recording(uint8_t *ram)
{
    record(ram);
    ain_tick(&heard, &audio, bus, 0x16, 1);
    put(AUD_OUTPUT, AIN_CHANGED);
    int64_t due = ain_deadline(&heard, bus, 20000000);
    assert(due > 5333000 && due < 5333700); /* 256 frames at 48 kHz */
    assert(ain_deadline(&heard, bus, 5000000) == 5000000);
    assert(!ain_tick(&heard, &audio, bus, 0x16, due - 10));
    assert(heard.position == 255 * 4 && get(AIN_STREAM + AIN_WRITE) == (RING >> 4) + 63);
    assert(ain_deadline(&heard, bus, 20000000) == due);
    assert(ain_tick(&heard, &audio, bus, 0x16, due));
    assert(get(AUD_BRIDGE_ST) == 0x10 && aud_pending(&audio, bus) == 1u << 25);
    put(AIN_STREAM + AIN_WRITE, 0xdead);
    assert(get(AIN_STREAM + AIN_WRITE) == (RING >> 4) + 64);

    /* An output's interrupt and this one share the word without loss. */
    aud_tick(&audio, bus, due);
    assert(get(AUD_BRIDGE_ST) == AIN_FILLED);
    put(AUD_BRIDGE_ST, AIN_FILLED);
    assert(!aud_pending(&audio, bus));

    /* A flush starts the count for the next interrupt afresh. */
    assert(!ain_tick(&heard, &audio, bus, 0x16, due + 4000000));
    put(AIN_STREAM + AUD_FLUSH, 1);
    assert(!ain_tick(&heard, &audio, bus, 0x16, due + 9000000));
    assert(ain_tick(&heard, &audio, bus, 0x16, due + 9400000));

    /* Collect a second through uneven polls. No frame is lost, the tone
     * goes on across the end of the ring and nothing lies outside it. */
    unsigned frames = 0, crossings[2] = {0}, filled = 0;
    int last[2] = {0}, peak[2] = {0};
    record(ram);
    ain_tick(&heard, &audio, bus, 0x16, 0);
    for (int64_t now = 0; now < 1000000000;) {
        uint32_t from = heard.position;
        now += 777777;
        now = now < 1000000000 ? now : 1000000000;
        ain_tick(&heard, &audio, bus, 0x16, now);
        for (; from != heard.position; from = (from + 4) % 4096, ++frames) {
            int16_t frame[2];
            memcpy(frame, ram + RING + from, 4);
            for (unsigned k = 0; k < 2; ++k) {
                crossings[k] += last[k] < 0 && frame[k] >= 0;
                last[k] = frame[k];
                peak[k] = frame[k] > peak[k] ? frame[k] : peak[k];
            }
        }
        filled += audio.bridge == AIN_FILLED;
        put(AUD_BRIDGE_ST, audio.bridge);
    }
    assert(frames == 48000 && filled == 48000 / 256);
    assert(crossings[0] == 399 && crossings[1] == 599); /* the first starts at zero */
    assert(peak[0] == 4096 && peak[1] == 4096);
    assert(ram[RING - 1] == 0xee && ram[RING + 4096] == 0xee);

    /* A stopped stream keeps its place. A flush returns to the start. */
    uint32_t held = heard.position;
    put(AIN_CONTROL, 0);
    ain_tick(&heard, &audio, bus, 0x16, 1500000000);
    assert(held && heard.position == held);
    put(AIN_STREAM + AUD_FLUSH, 1);
    assert(!heard.position && get(AIN_STREAM + AIN_WRITE) == RING >> 4);

    /* A long pause of the board records one second at most. */
    put(AIN_CONTROL, AUD_RUN);
    ain_tick(&heard, &audio, bus, 0x16, 90000000000);
    assert(heard.position == 48000 * 4 % 4096);

    /* The sine stays within 0.2 percent of the peak of a true one. */
    for (unsigned i = 0; i < 480; ++i) {
        assert(ain_sine(i) == -ain_sine(i + 120) && ain_sine(i) == ain_sine(i + 240));
    }
    assert(!ain_sine(0) && abs(ain_sine(20) - 2048) < 9 && abs(ain_sine(40) - 3547) < 9);
    assert(ain_sine(60) == 4096);
}

static void check_source(uint8_t *ram)
{
    /* HDMI 1 to 4: a locked source with a PCM format. The mode alone is
     * only the host's wish. */
    assert(!ain_source(video));
    sx7_put(video, SX7A_AUDIO_REPORT + 8, 4, 9);
    assert(!ain_source(video));
    sx7_put(video, SX7A_AUDIO_REPORT + 4, 4, 0x18010);
    assert(ain_source(video) == 0x16);
    sx7_put(video, SX7A_RX_CLOCK, 4, 0x18010);
    /* On HDMI 5 a receiver that stays locked behind it does not count.
     * The converter reports color 1 and 48 kHz. */
    sx7_put(video, SX7A_FRC_SOURCE, 4, 6);
    sx7_put(video, SX7A_HDMI5_STATUS, 4, 0);
    assert(!ain_source(video));
    sx7_put(video, SX7A_HDMI5_STATUS, 4, 0x10000010);
    assert(ain_source(video) == (AIN_QUIET | 0x38));
    sx7_put(video, SX7A_HDMI5_STATUS, 4, 0x93078010);
    assert(ain_source(video) == 0x38);
    sx7_put(video, SX7A_FRC_SOURCE, 4, 5);
    sx7_put(video, SX7A_AUDIO_REPORT + 8, 4, 0);
    assert(ain_source(video) == (AIN_QUIET | 0x16));
    /* Such a device has a status of its own, at both receivers. */
    record(ram);
    processor[0x0004] = processor[0x0008] = 0xf000;
    ain_tick(&heard, &audio, bus, ain_source(video), heard.last);
    assert(get(AIN_STATUS) == 0x1000100 && processor[0x800a] == 0x40 && processor[0x8006] == 0x40);
    processor[0x0004] = 0;
    sx7_put(video, SX7A_RX_CLOCK, 4, 0);
}

/* AC-3 and E-AC-3 arrive on stream 1 as whole bursts at their distance,
 * each frame complete behind its preamble, while stream 0 hears nothing. */
static void check_coded(uint8_t *ram)
{
    static const struct { uint16_t source; uint32_t status, burst, period, rate; const uint8_t *data; } cases[] = {
        {0x116, 0x2010201, 3072u << 16 | 1, 1536, 48000, cod_ac3},
        {0x1538, 0x2150215, 384u << 16 | 21, 6144, 192000, cod_eac3},
    };
    const uint32_t size = 65536;
    for (unsigned i = 0; i < 2; ++i) {
        record(ram);
        put(COD_CONTROL, 0x80000000);
        put(COD_FORMAT, 0x8017);
        put(COD_STREAM + AUD_START, RING >> 4);
        put(COD_STREAM + AUD_END, (RING + size - 1) >> 4);
        put(COD_STREAM + AUD_LENGTH, 0x18);
        put(COD_STREAM + AUD_CONFIG, 0x2407);
        put(AIN_CONTROL, 0);
        processor[0x0008] = i ? 0x8000 : 0xf000;
        ain_tick(&heard, &audio, bus, cases[i].source, 1);
        assert(get(AIN_STATUS) == cases[i].status && !(processor[0x800a] & AIN_CODED));
        put(AUD_OUTPUT, get(AUD_OUTPUT));
        int64_t due = ain_deadline(&heard, bus, 1000000000);
        assert(due > 1 && llabs(due - 96 * 1000000000ll / cases[i].rate) < 10);
        assert(ain_tick(&heard, &audio, bus, cases[i].source, due) && get(AUD_BRIDGE_ST) == COD_FILLED);
        assert(get(AUD_OUTPUT) == COD_SYNCED && get(COD_SYNC) == 1 && get(COD_BURST) == cases[i].burst);

        ain_tick(&heard, &audio, bus, cases[i].source, 70000000); /* two periods and more */
        assert(get(AIN_STATUS) == (cases[i].status | 0x200020) && processor[0x800a] == (0xa0 | cases[i].source >> 8));
        for (unsigned n = 0; n < 2; ++n) {
            const uint8_t *at = ram + RING + n * cases[i].period * 4, *data = cases[i].data + n * COD_BYTES;
            assert(!memcmp(at, (uint8_t[]){0x72, 0xf8, 0x1f, 0x4e}, 4));
            for (unsigned k = 0; k < COD_BYTES; ++k) {
                assert(at[8 + (k ^ 1)] == data[k]);
            }
            assert(!at[8 + COD_BYTES] && !at[cases[i].period * 4 - 1]);
        }
        /* A receiver that listens to the other line, or is off, hears nothing. */
        for (unsigned n = 0; n < 2; ++n) {
            uint16_t own = processor[0x0008];
            processor[0x0008] = n ? own & 0x7fff : own ^ 0x7000;
            put(AUD_OUTPUT, get(AUD_OUTPUT));
            uint32_t place = heard.coded.position;
            ain_tick(&heard, &audio, bus, cases[i].source, 72000000 + 4000000 * n);
            assert(get(AUD_OUTPUT) == AIN_CHANGED && !get(COD_SYNC) && !get(AIN_STATUS) && !processor[0x800a]);
            assert(heard.coded.position == place);
            processor[0x0008] = own;
            ain_tick(&heard, &audio, bus, cases[i].source, 74000000 + 4000000 * n);
            assert(get(AIN_STATUS) == cases[i].status);
            ain_tick(&heard, &audio, bus, cases[i].source, 74000000 + 4000000 * n);
        }
        while (!get(COD_SYNC)) {
            ain_tick(&heard, &audio, bus, cases[i].source, heard.last + 1000000);
        }
        /* The end of the sound is reported once. */
        put(AUD_OUTPUT, get(AUD_OUTPUT));
        ain_tick(&heard, &audio, bus, 0, heard.last + 1000000);
        assert(get(AUD_OUTPUT) == (COD_SYNCED | AIN_CHANGED) && !get(COD_SYNC) && !get(AIN_STATUS));
    }
}

/* A band changes a tone at its frequency by its gain and leaves a distant
 * one alone, and only while the speakers' route passes the tone control. */
static void check_tone(void)
{
    static uint16_t registers[65536];
    static const struct { uint16_t mode, bass, low, middle; double hertz, gain; } cases[] = {
        {1, 0, 0, 48 << 8, 1000, 2}, {1, 0, 0, 0xd000, 1000, 0.5}, {1, 0, 0, 48 << 8, 30, 1},
        {0, 48 << 8, 0, 0, 20, 2}, {0, 48, 0, 0, 20000, 2}, {1, 0, 0, 0, 1000, 1},
    };
    for (unsigned i = 0; i < 6; ++i) {
        SX7Tone tone = {0};
        registers[0x20] = 0x2e2f;
        registers[0x36] = 0x6263;
        registers[0x8052] = 0x72;
        registers[TON_MODE] = cases[i].mode;
        registers[TON_BASS] = cases[i].bass;
        registers[TON_BAND + 1] = cases[i].middle;
        for (unsigned through = 0; through < 2; ++through) {
            registers[0x8052] = through ? 0x72 : 0x3a;
            ton_setup(&tone, registers, 0x20, 48000);
            int peak = 0;
            for (unsigned n = 0; n < 48000; ++n) {
                int16_t out = ton_apply(&tone, 0, (int16_t)lrint(8000 * sin(6.283185307 * cases[i].hertz * n / 48000)));
                peak = n > 24000 && out > peak ? out : peak;
            }
            assert(fabs(peak / 8000.0 - (through ? cases[i].gain : 1)) < 0.03);
        }
    }
}

/* The peak of the left channel in the sixth second of a tone. */
static int effect(SX7Srs *s, int left, int right, double hertz)
{
    int peak = 0;
    for (unsigned n = 0; n < 288000; ++n) {
        double wave = sin(6.283185307 * hertz * n / 48000);
        int16_t frame[2] = {(int16_t)lrint(left * wave), (int16_t)lrint(right * wave)};
        srs_apply(s, frame);
        peak = n > 240000 && frame[0] > peak ? frame[0] : peak;
    }
    return peak;
}

/* Leveling brings loud and quiet sound together. Surround widens a stereo
 * sound more than it raises a middle one. The routes are a stock guest's:
 * the optical output has neither. */
static void check_effects(void)
{
    static uint16_t registers[65536];
    static const uint16_t stock[][2] = {
        {0x20, 0x2e2f}, {0x36, 0x6263}, {0x8052, 0x98}, {0x90, 0x9a9b}, {0x96, 0x7273}, {0x8062, 0x5c},
        {0x168, 0x7c7d}, {0x8100, 0x4a}, {0x8102, 0x86}, {0x7c, 0xa6a7}, {0x10c, 0x8081}, {0x77, 0xacad},
        {0x10f, 0x3a3b}, {0x0d, 0xaeaf}, {0x4d, 0x696a}, {0x8059, 0x3a}, {0xe00a, 0xaa}, {0xe10a, 0xaa},
        {0xe00d, 0x800}, {0xe205, 0x8000}, {0xe209, 0x1333}, {0xe20d, 0x3fff}, {0xe20e, 0x555}, {0xe210, 0x5fff},
    };
    for (unsigned i = 0; i < sizeof(stock) / sizeof(*stock); ++i) {
        registers[stock[i][0]] = stock[i][1];
    }
    SX7Srs srs = {0};
    srs_setup(&srs, registers, 0x20, 48000);
    assert(effect(&srs, 8000, -8000, 1000) == 8000);
    registers[SRS_LEVEL_ON] = 1;
    srs_setup(&srs, registers, 0x0d, 48000);
    assert(!srs.leveling);
    srs_setup(&srs, registers, 0x20, 48000);
    int loud = effect(&srs, 30000, 30000, 1000), quiet = effect(&srs, 1500, 1500, 1000);
    assert(abs(loud - quiet) < 250 && loud > 3500 && loud < 4700);
    registers[SRS_LEVEL_ON] = 0;
    registers[SRS_ENABLE] = 0xb00;
    srs_setup(&srs, registers, 0x20, 48000);
    int wide = effect(&srs, 8000, -8000, 1000), middle = effect(&srs, 8000, 8000, 1000);
    assert(!srs.leveling && wide > 11000 && middle > 8000 && middle < 9500);
    assert(effect(&srs, 8000, 8000, 40) > 13000);
    registers[0x7c] = 0; /* a stage that nothing leads to */
    srs_setup(&srs, registers, 0x20, 48000);
    assert(!srs.surround);
}

/* A synthetic guest loops the input ring into the speaker output. The
 * HDMI receiver stays locked. Change the route near both tones' peaks,
 * first abruptly, then with a guest-written 0.25 dB step every 0.5 ms
 * down to -48 dB and back. The controller does not make this ramp itself. */
static unsigned hub_switch(uint8_t *ram, bool ramp)
{
    enum { BLOCK = 24, OFF = 201, ON = OFF + 2000, FADE = 192 };
    uint8_t *page = calloc(1, 1u << 20);
    assert(page);
    record(ram);
    audio.sound = (SX7Sound){.ram = ram, .page = page};
    processor[SND_TRIM(0)] = processor[SND_TRIM(1)] = 0;
    const uint32_t *head = (const uint32_t *)(page + SND_PAGE);
    int last[2] = {0}, peak = 0;
    for (int block = 0; block < ON + OFF; ++block) {
        bool hub = block >= OFF && block < ON;
        int distance = block < OFF ? OFF - block - 1 : hub ? 0 : block - ON;
        int steps = ramp && distance < FADE ? distance - FADE : 0;
        processor[AIN_ROUTE] = hub ? 0 : 0x1617;
        processor[SND_VOLUME] = steps * 64;
        snd_volume(&audio.sound, processor);
        SX7AudioRun run = {.start = RING, .ring = 4096, .position = heard.position,
                           .frames = BLOCK, .rate = AIN_RATE, .channels = 2, .bytes = 2};
        ain_tick(&heard, &audio, bus, AIN_MAIN, (block + 1) * 500000LL);
        assert(heard.position == (run.position + BLOCK * 4) % run.ring);
        snd_play(&audio.sound, &run, NULL, 0);
        assert(head[SND_RATE] == AIN_RATE && head[SND_COUNT] == (unsigned)(block + 1) * BLOCK);
        for (unsigned k = 0; k < 2; ++k) {
            /* The host applies the published gain, as in sim.sound.Samples. */
            int gain = (int16_t)(head[SND_GAINS] >> (k * 16));
            assert(gain == steps);
            double factor = pow(10, gain / 80.0);
            for (unsigned i = head[SND_COUNT] - BLOCK; i < head[SND_COUNT]; ++i) {
                int16_t raw;
                memcpy(&raw, page + SND_RING + 4 * (i % SND_FRAMES) + 2 * k, 2);
                double wave = sin(6.283185307179586 * (400 + 200 * k) * i / AIN_RATE);
                assert(hub ? raw == 0 : fabs(raw - 4096 * wave) < 9);
                int sample = lrint(raw * factor), step = abs(sample - last[k]);
                peak = step > peak ? step : peak;
                last[k] = sample;
            }
        }
    }
    audio.sound.page = NULL;
    free(page);
    return peak;
}

static void check_capture(void)
{
    uint8_t *ram = calloc(1, RING + 65536 + 4096);
    assert(ram);
    check_source(ram);
    check_detection(ram);
    check_recording(ram);
    check_coded(ram);
    unsigned cut = hub_switch(ram, false), smooth = hub_switch(ram, true);
    /* At most 330 counts for the 600 Hz tone plus 117 for a gain step. */
    printf("Hub speaker PCM, peak sample step: abrupt %u, ramped %u\n", cut, smooth);
    assert(cut > 3800 && smooth <= 447);
    assert(ain_register(AIN_STREAM + AIN_WRITE) && aud_register(AIN_STATUS));
    assert(!ain_register(AIN_STREAM - 4) && !ain_register(AIN_STREAM + 0x80));
    heard = (SX7AudioIn){0};
    free(ram);
}

int main(void)
{
    check_rates();
    check_interrupts();
    check_samples();
    check_bursts();
    check_registers();
    check_capture();
    check_tone();
    check_effects();
    return 0;
}
