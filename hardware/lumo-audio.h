/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Playback side of the AV core's audio hardware: the bridge that reads
 * PCM rings from memory and the serial outputs that pace it. The AV core
 * owns one SX7AudioOut. Every call holds the device lock and uses virtual
 * nanoseconds.
 *
 * Streams 0 to 2 feed I2S outputs 1 to 3 and stream 3 feeds S/PDIF. The
 * firmware programs a sample clock, writes the length of a burst of audio
 * frames to the output's configuration word, then flushes and triggers
 * the stream's ring. From then on the read pointer advances by whole
 * audio frames at the sample rate. The firmware takes its free space, its
 * remaining play time and the audio clock for lip sync from that pointer.
 *
 * Two interrupt inputs report progress. Input 23 carries the output
 * status word: a burst ended, and the next began with the length that the
 * configuration word held then. Input 25 carries the bridge status word:
 * another INTERRUPTLEN bytes were read. Both are levels here, cleared by
 * writing ones to the status word.
 *
 * An output that gets no new length repeats the old one and goes on
 * reading its ring. The stock firmware relies on it: its S/PDIF driver
 * writes the length only when it changes, and with no samples left it
 * fills the ring with zeros and counts them as played.
 *
 * The error word is also cleared by writing ones. No error is modeled, so
 * it reads zero. The firmware closes an output and drops the samples it
 * still holds, end mark included, when it finds an error bit there.
 *
 * Register names and offsets come from the stock firmware's own debug
 * table, bit meanings from its use of them. That stream N always feeds
 * output N and that pause stops the ring are assumptions. Not modeled:
 * FIFO errors, the fetch-ahead of the hardware FIFO and the S/PDIF output's
 * own packing of compressed sound, which the stock firmware leaves unused.
 * The delay lines behind outputs 1 and 4 share this register block. Only
 * the host's copies apply them, see hardware/lumo-delay.h. The host's copy
 * of the speaker output is made by hardware/lumo-sound.h, and that of the
 * optical socket by hardware/lumo-spdif.h. Each gets the PCM of the stream
 * that its route in the audio processor leads to, and the socket stream 3 too.
 * Capture from HDMI shares both interrupt words and is in
 * hardware/lumo-audio-in.h. */
#ifndef LUMO_AUDIO_H
#define LUMO_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#include "lumo-sound.h"
#include "lumo-spdif.h"

#define AUD_STREAMS     4u
#define AUD_OUTPUT_IRQ  23u
#define AUD_BRIDGE_IRQ  25u
#define AUD_OUTPUT      0x11002000u  /* status, write one to clear */
#define AUD_OUTPUT_MASK 0x11002004u  /* a one enables the source */
#define AUD_ERROR       0x11002008u  /* FIFO errors, write one to clear */
#define AUD_BRIDGE      0x11006000u
#define AUD_ENABLE      0x11006384u  /* bit 0 */
#define AUD_BRIDGE_MASK 0x11006388u
#define AUD_BRIDGE_ST   0x1100638cu  /* status, write one to clear */
#define AUD_RUN         0x80000000u
#define AUD_LOAD        0x40000000u  /* take this burst now */
#define AUD_PAUSE       0x00100000u
enum { /* offsets in one bridge stream, 0x40 apart from 0x11006280 */
    AUD_START = 0x00, AUD_END = 0x04, AUD_LENGTH = 0x0c, AUD_CONFIG = 0x10,
    AUD_FLUSH = 0x14, AUD_TRIGGER = 0x18, AUD_READ = 0x1c,
};

typedef struct {
    uint64_t phase;    /* progress towards the next frame, below one period */
    uint32_t burst;    /* frames left in the running burst */
    uint32_t position; /* bytes read since the start of the ring */
    uint32_t since;    /* bytes read since the last bridge interrupt */
    bool armed;
} SX7AudioStream;

typedef struct {
    int64_t last;      /* time of the last catch-up */
    uint32_t output, bridge; /* status words */
    SX7AudioStream stream[AUD_STREAMS];
    SX7Sound sound;    /* both set by the owner, or empty */
    SX7Spdif optical;
} SX7AudioOut;

static inline uint32_t aud_stream(unsigned n)
{
    return AUD_BRIDGE + 0x280 + 0x40 * n;
}

static inline uint32_t aud_config(unsigned n)
{
    return n < 3 ? AUD_OUTPUT + 0x1c + 8 * n : AUD_OUTPUT + 0x30;
}

static inline uint32_t aud_burst_bit(unsigned n)
{
    return n < 3 ? 0x40000u >> n : 0x8000u;
}

/* One frame in units of 1/(324 x 65536) ns/1000, or zero while stopped.
 * I2S clocks are 324 MHz over the rate with 16 fraction bits. S/PDIF
 * uses 15 and keeps flags in its low byte. */
static inline uint64_t aud_period(uint8_t *bus, unsigned n)
{
    uint32_t config = sx7_get(bus, aud_config(n), 4);
    uint32_t clock = n < 3 ? sx7_get(bus, aud_config(n) - 4, 4)
                           : sx7_get(bus, AUD_OUTPUT + 0x68, 4) & ~0xffu;
    if (!(config & AUD_RUN) || (config & AUD_PAUSE)) {
        return 0;
    }
    return (uint64_t)clock * (n < 3 ? 1000 : 2000);
}

/* Frames per second to the nearest one, or zero while stopped. */
static inline uint32_t aud_rate(uint8_t *bus, unsigned n)
{
    uint64_t period = aud_period(bus, n);
    return period ? (1000000000ull * 324 * 65536 + period / 2) / period : 0;
}

/* Bytes in one frame of the ring: channels times bytes per sample. */
static inline uint32_t aud_width(uint8_t *bus, unsigned n)
{
    uint32_t config = sx7_get(bus, aud_stream(n) + AUD_CONFIG, 4);
    return (config >> 14 & 15) * (config >> 8 & 7);
}

/* Bytes in the ring of the stream at this address. END names its last
 * 16-byte unit. Ring addresses are 24 bits of such units, so a ring lies
 * below 256 MiB. */
static inline uint32_t aud_ring(uint8_t *bus, uint32_t stream)
{
    uint32_t start = sx7_get(bus, stream + AUD_START, 4) & 0xffffff;
    uint32_t end = sx7_get(bus, stream + AUD_END, 4) & 0xffffff;
    return end >= start ? (end - start + 1) << 4 : 0;
}

/* The rate at which the stream's output reads its ring now, silence
 * included, or zero. */
static inline uint32_t aud_playing(const SX7AudioOut *a, uint8_t *bus, unsigned n)
{
    const SX7AudioStream *q = &a->stream[n];
    bool reads = q->armed && q->burst && aud_ring(bus, aud_stream(n)) && aud_width(bus, n);
    return reads ? aud_rate(bus, n) : 0;
}

static inline void aud_publish(SX7AudioOut *a, uint8_t *bus, unsigned n)
{
    uint32_t start = sx7_get(bus, aud_stream(n) + AUD_START, 4) & 0xffffff;
    sx7_put(bus, aud_stream(n) + AUD_READ, 4, start + (a->stream[n].position >> 4));
}

static inline void aud_read_ring(SX7AudioOut *a, uint8_t *bus, unsigned n, uint32_t frames)
{
    SX7AudioStream *q = &a->stream[n];
    uint32_t ring = aud_ring(bus, aud_stream(n)), width = aud_width(bus, n);
    uint32_t length = (sx7_get(bus, aud_stream(n) + AUD_LENGTH, 4) & 0xffffff) << 4;
    if (!q->armed || !ring || !width) {
        return;
    }
    const uint16_t *processor = a->optical.processor;
    bool speakers = n < 3 && n == rou_output(processor, SND_ROUTE);
    bool socket = n < 3 && n == rou_output(processor, SPD_ROUTE);
    if (speakers || socket || n == 3) {
        uint32_t config = sx7_get(bus, aud_stream(n) + AUD_CONFIG, 4);
        SX7AudioRun run = {
            .start = (sx7_get(bus, aud_stream(n) + AUD_START, 4) & 0xffffff) << 4,
            .ring = ring, .position = q->position, .frames = frames, .rate = aud_rate(bus, n),
            .channels = config >> 14 & 15, .bytes = config >> 8 & 7,
        };
        if (speakers) {
            snd_play(&a->sound, &run, processor, processor ? dly_samples(bus, processor, SND_ROUTE) : 0);
        }
        if (socket || n == 3) {
            spd_play(&a->optical, bus, n == 3 ? SPD_AV : SPD_OWN, &run);
        }
    }
    uint64_t bytes = (uint64_t)frames * width;
    q->position = (q->position + bytes) % ring;
    if (length && q->since + bytes >= length) {
        a->bridge |= 0x400u << n;
    }
    q->since = length ? (q->since + bytes) % length : 0;
    aud_publish(a, bus, n);
}

/* Play every frame due by now. Returns true when a status bit was newly
 * set. Boundaries that pass before a clear merge into one interrupt. */
static inline bool aud_tick(SX7AudioOut *a, uint8_t *bus, int64_t now)
{
    uint32_t output = a->output, bridge = a->bridge;
    uint64_t gone = now > a->last ? now - a->last : 0;
    a->last = now;
    gone = gone < 1000000000 ? gone : 1000000000; /* the products below fit */
    for (unsigned n = 0; n < AUD_STREAMS; ++n) {
        SX7AudioStream *q = &a->stream[n];
        uint64_t period = aud_period(bus, n);
        if (!period) {
            continue;
        }
        if (!q->burst) { /* zero length: the next burst starts a fresh frame */
            q->phase = 0;
            continue;
        }
        q->phase += gone * 324 * 65536;
        uint64_t frames = q->phase / period;
        q->phase %= period;
        while (frames && q->burst) {
            uint32_t part = frames < q->burst ? frames : q->burst;
            aud_read_ring(a, bus, n, part);
            frames -= part;
            q->burst -= part;
            if (!q->burst) {
                a->output |= aud_burst_bit(n);
                q->burst = sx7_get(bus, aud_config(n), 4) & 0xffff;
            }
        }
    }
    sx7_put(bus, AUD_OUTPUT, 4, a->output);
    sx7_put(bus, AUD_BRIDGE_ST, 4, a->bridge);
    return (a->output & ~output) || (a->bridge & ~bridge);
}

/* Tell the host what the optical socket sends, after aud_tick. */
static inline void aud_report(SX7AudioOut *a, uint8_t *bus)
{
    spd_report(&a->optical, bus, aud_playing(a, bus, rou_output(a->optical.processor, SPD_ROUTE)),
               aud_playing(a, bus, 3));
}

/* Interrupt inputs currently asserted, by input number. */
static inline uint64_t aud_pending(const SX7AudioOut *a, uint8_t *bus)
{
    uint64_t sources = 0;
    if (a->output & sx7_get(bus, AUD_OUTPUT_MASK, 4)) {
        sources |= 1ull << AUD_OUTPUT_IRQ;
    }
    if ((sx7_get(bus, AUD_ENABLE, 4) & 1) && (a->bridge & sx7_get(bus, AUD_BRIDGE_MASK, 4))) {
        sources |= 1ull << AUD_BRIDGE_IRQ;
    }
    return sources;
}

/* Bring a scheduled poll forward to the next interrupt, never back. */
static inline int64_t aud_deadline(const SX7AudioOut *a, uint8_t *bus, int64_t now, int64_t wake)
{
    for (unsigned n = 0; n < AUD_STREAMS; ++n) {
        const SX7AudioStream *q = &a->stream[n];
        uint64_t period = aud_period(bus, n);
        if (!period || !q->burst) {
            continue;
        }
        uint64_t frames = q->burst;
        uint32_t width = aud_width(bus, n);
        uint32_t length = (sx7_get(bus, aud_stream(n) + AUD_LENGTH, 4) & 0xffffff) << 4;
        if (q->armed && width && length > q->since) {
            uint64_t left = (length - q->since + width - 1) / width;
            frames = left < frames ? left : frames;
        }
        /* The scheduled poll is close, so a far boundary needs no sum. */
        uint64_t units = 324 * 65536, span = wake > now ? wake - now : 0;
        if ((frames - 1) * (period / units) < span) {
            int64_t due = a->last + (frames * period - q->phase + units - 1) / units;
            wake = due > now && due < wake ? due : wake;
        }
    }
    return wake;
}

/* Apply a 32-bit store after the caller has caught up and written the
 * bus page. Returns true when the interrupt inputs may have changed. */
static inline bool aud_write(SX7AudioOut *a, uint8_t *bus, uint32_t reg, uint32_t value)
{
    if (reg == AUD_OUTPUT || reg == AUD_BRIDGE_ST) {
        uint32_t *status = reg == AUD_OUTPUT ? &a->output : &a->bridge;
        *status &= ~value;
        sx7_put(bus, reg, 4, *status);
        return true;
    }
    if (reg == AUD_ERROR) {
        sx7_put(bus, reg, 4, 0);
        return false;
    }
    if (reg == AUD_OUTPUT_MASK || reg == AUD_ENABLE || reg == AUD_BRIDGE_MASK) {
        return true;
    }
    for (unsigned n = 0; n < AUD_STREAMS; ++n) {
        SX7AudioStream *q = &a->stream[n];
        if (reg == aud_config(n)) {
            if (!(value & AUD_RUN)) {
                q->burst = 0;
                q->phase = 0;
            } else if ((value & AUD_LOAD) || !q->burst) {
                q->burst = value & 0xffff;
            }
            return false; /* a running burst ends before a new length counts */
        }
        uint32_t offset = reg - aud_stream(n);
        if (offset == AUD_FLUSH && (value & 1)) {
            q->position = q->since = 0;
            q->armed = false;
        } else if (offset == AUD_TRIGGER && (value & 1)) {
            q->armed = true;
        }
        if (offset < 0x40) { /* the pointer is read only and follows START */
            aud_publish(a, bus, n);
            return false;
        }
    }
    return false;
}

/* Registers whose value or effect depends on the time of the access. */
static inline bool aud_register(uint32_t reg)
{
    return reg - AUD_OUTPUT < 0x88 || reg - (AUD_BRIDGE + 0x280) < 0x114;
}

#endif
