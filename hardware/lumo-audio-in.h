/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HDMI sound on its way into the AV core's memory.
 *
 * The selected HDMI input hands its audio to a separate audio processor,
 * which the AV core reaches through the register ports at 0x11004000. It
 * finds out what the source sends. Its register AIN_ROUTE selects what
 * goes on to the AV core as PCM at 48 kHz: the receiver of HDMI 1
 * to 4, the S/PDIF line from the converter behind HDMI 5 or, on other
 * inputs, nothing. Capture stream 0 of the audio bridge writes that to a
 * ring in memory without a break, silence included. The stock firmware
 * decodes the ring and plays it through the speaker output in
 * hardware/lumo-audio.h. Compressed sound takes another
 * way, through stream 1 in hardware/lumo-coded.h, and stream 0 gets silence.
 *
 * The AV core owns one SX7AudioIn. Every call holds the device lock and
 * uses virtual nanoseconds. Whether sound arrives comes from the reports
 * that the receiver (hardware/lumo-hdmi-audio.h) and, for HDMI 5, the
 * converter (hardware/lumo-frcx.h) leave in the sx7video page.
 *
 * The audio processor has two S/PDIF receivers. Each hears only the line that
 * its control register chooses, and tells in a status byte what arrives:
 * AIN_LOCKED, AIN_CODED with the burst type in bits 4:0, or AIN_IDLE for a
 * device without sound. The firmware polls the byte of the second, 0x800a.
 * Stream 1 follows the second one too. A TV with the wrong line there stayed
 * silent. The output block has a word of its own for that receiver at
 * AIN_STATUS and latches AIN_CHANGED in its status word. Until the firmware
 * sees the lock it only listens to stream 1, so PCM would stay silent.
 *
 * The values and times were measured on a TV. AIN_STATUS follows within 5 ms
 * and names the type at once, but calls it compressed only with the second
 * burst, 31 to 37 ms later for AC-3. The status bytes change at the same time.
 * With compressed sound they wait for the second burst and keep their old
 * value until then. Zero without a device is an assumption.
 *
 * The samples are the test source's own: 400 Hz on the left and 600 Hz on
 * the right, 18 dB below full scale, as in the bench's stereo test
 * (sim/pcm.py).
 *
 * Register meanings come from the stock firmware's use of them. It assumes
 * 48 kHz for all PCM from HDMI, from which the resampling is inferred. Not
 * modeled: samples other than 16 bits, the analog inputs
 * and everything else that the audio processor can route or change on this
 * way. hardware/lumo-sound.h covers its speaker volume. */
#ifndef LUMO_AUDIO_IN_H
#define LUMO_AUDIO_IN_H

#include "lumo-coded.h"
#include "lumo-connectors.h"
#include "lumo-source.h"

#define AIN_RATE      48000u
#define AIN_PERIOD    240u         /* frames until both tones repeat */
#define AIN_LOCKED    0x80u        /* linear PCM: no format bits */
#define AIN_CODED     0x20u
#define AIN_IDLE      0x40u        /* a device without sound */
/* Bit 15 of a control register turns the receiver on. Bits 14:12 choose its line: 7 is the
 * receiver of HDMI 1 to 4 and 0 the converter behind HDMI 5. */
#define AIN_ROUTE     0x0130u      /* there too: a source per channel, left on top */
#define AIN_MAIN      0x16u        /* HDMI 1 to 4, left. The right is one more */
#define AIN_HDMI5     0x38u        /* the converter's S/PDIF, likewise */
#define AIN_STATUS    0x11002010u  /* what the second receiver hears, twice, read only */
#define AIN_SOUND     0x200u       /* there: with the burst type in bits 4:0 */
#define AIN_NONE      0x100u       /* there: a device without sound */
#define AIN_QUIET     0x8000u      /* in a source: the device sends no sound */
#define AIN_CHANGED   0x00100000u  /* in AUD_OUTPUT */
#define AIN_CONTROL   0x11002034u  /* AUD_RUN */
#define AIN_FORMAT    0x11002038u
#define AIN_PACKED    0x00008000u  /* take compressed data only */
#define AIN_STREAM    (AUD_BRIDGE + 0x100u) /* offsets as for playback, but: */
#define AIN_WRITE     0x18u        /* write pointer, 16-byte units, read only */
#define AIN_FILLED    0x10u        /* in AUD_BRIDGE_ST: LENGTH more bytes */

enum { AIN_FIRST, AIN_SECOND, AIN_RECEIVERS };
static const struct { uint16_t control, status; } ain_registers[AIN_RECEIVERS] = {{0x0004, 0x8006}, {0x0008, 0x800a}};

typedef struct {
    uint16_t heard;      /* the source if this receiver listens to it, or 0 */
    uint16_t shown;      /* the one that its status byte describes */
    uint32_t settle;     /* ns until the second burst */
} SX7AudioReceiver;

typedef struct {
    int64_t last;        /* time of the last catch-up */
    uint64_t phase;      /* progress towards the next frame, below 10^9 */
    uint32_t position;   /* bytes written since the start of the ring */
    uint32_t since;      /* bytes written since the last bridge interrupt */
    unsigned tone;       /* frames into the tone, below AIN_PERIOD */
    uint16_t source;     /* AIN_MAIN or AIN_HDMI5 while it brings sound, or 0.
                            The upper byte holds a compressed one's burst type */
    SX7AudioReceiver receivers[AIN_RECEIVERS];
    SX7Coded coded;
    uint8_t *ram;        /* the first 256 MiB. This and the next: set by the owner */
    uint16_t *processor; /* the audio processor's 65536 registers */
} SX7AudioIn;

/* Which HDMI input brings sound? Panel route 6 shows HDMI 5, whose status
 * word holds its format and sample rate. The other inputs share a receiver.
 * Its report names the locked source and its format. AIN_QUIET marks a device
 * that sends a picture without sound. */
static inline uint16_t ain_source(uint8_t *video)
{
    bool fifth = sx7_get(video, SX7A_FRC_SOURCE, 4) == 6;
    uint32_t status = sx7_get(video, SX7A_HDMI5_STATUS, 4);
    uint16_t line = fifth ? AIN_HDMI5 : AIN_MAIN;
    unsigned mode = fifth ? status >> 16 & 15 : sx7_get(video, SX7A_AUDIO_REPORT + 8, 4);
    if (!mode || !(fifth ? status >> 20 & 255 : sx7_get(video, SX7A_AUDIO_REPORT + 4, 4))) {
        return (fifth ? status : sx7_get(video, SX7A_RX_CLOCK, 4)) ? AIN_QUIET | line : 0;
    }
    unsigned type = mode == SX7A_AC3 ? COD_AC3 : mode == SX7A_EAC3 ? COD_EAC3 : 0;
    return type << 8 | line;
}

/* One sine period in AIN_PERIOD steps, by Bhaskara's approximation. It
 * stays within 0.2 percent of the peak. */
static inline int16_t ain_sine(unsigned step)
{
    unsigned x = step % (AIN_PERIOD / 2), arc = x * (AIN_PERIOD / 2 - x);
    int level = 4096 * 4 * arc / (18000 - arc);
    return step % AIN_PERIOD < AIN_PERIOD / 2 ? level : -level;
}

/* What the audio processor sends for one channel's source number now, as
 * PCM. Compressed sound matches no source number, so it gives silence. */
static inline uint16_t ain_sample(const SX7AudioIn *in, uint8_t source)
{
    unsigned channel = source - in->source;
    return in->source && channel < 2 ? ain_sine((2 + channel) * in->tone) : 0;
}

static inline bool ain_running(uint8_t *bus)
{
    return (sx7_get(bus, AIN_CONTROL, 4) & AUD_RUN) && !(sx7_get(bus, AIN_FORMAT, 4) & AIN_PACKED) &&
           aud_ring(bus, AIN_STREAM) && (sx7_get(bus, AIN_STREAM + AUD_CONFIG, 4) >> 8 & 7) == 2;
}

/* From the first burst of a source to the second, 0 for PCM. */
static inline uint32_t ain_settle(uint16_t source)
{
    unsigned type = source >> 8 & 31;
    return type ? UINT64_C(1000000000) * cod_period(type) / cod_rate(type) : 0;
}

/* Follow the source for one receiver. */
static inline void ain_receive(SX7AudioIn *in, unsigned n, uint16_t source, uint64_t gone)
{
    SX7AudioReceiver *r = &in->receivers[n];
    unsigned line = (source & 255) == AIN_HDMI5 ? 8 : 15;
    source = in->processor[ain_registers[n].control] >> 12 == line ? source : 0;
    if (source != r->heard) {
        r->heard = source;
        r->settle = ain_settle(source);
    } else {
        r->settle = gone < r->settle ? r->settle - gone : 0;
    }
    r->shown = r->settle ? r->shown : r->heard;
}

/* The word at AIN_STATUS. */
static inline uint32_t ain_status(const SX7AudioIn *in)
{
    const SX7AudioReceiver *r = &in->receivers[AIN_SECOND];
    unsigned type = r->heard >> 8 & 31;
    uint32_t half = !r->heard ? 0 : r->heard & AIN_QUIET ? AIN_NONE
                  : AIN_SOUND | type | (type && !r->settle ? AIN_CODED : 0);
    return half << 16 | half;
}

static inline void ain_publish(const SX7AudioIn *in, uint8_t *bus)
{
    uint32_t start = sx7_get(bus, AIN_STREAM + AUD_START, 4) & 0xffffff;
    sx7_put(bus, AIN_STREAM + AIN_WRITE, 4, start + (in->position >> 4));
    sx7_put(bus, AIN_STATUS, 4, ain_status(in));
    for (unsigned n = 0; n < AIN_RECEIVERS; ++n) {
        uint16_t shown = in->receivers[n].shown;
        unsigned type = shown >> 8 & 31;
        in->processor[ain_registers[n].status] = !shown ? 0 : shown & AIN_QUIET ? AIN_IDLE
                                               : AIN_LOCKED | (type ? AIN_CODED | type : 0);
    }
}

/* Record every frame due by now from what ain_source returned. Returns true
 * when a status bit of the outputs or the bridge was newly set. Call before
 * aud_tick. */
static inline bool ain_tick(SX7AudioIn *in, SX7AudioOut *out, uint8_t *bus, uint16_t source, int64_t now)
{
    uint32_t output = out->output, bridge = out->bridge;
    uint64_t gone = now > in->last ? now - in->last : 0;
    in->last = now;
    uint32_t before = ain_status(in);
    for (unsigned n = 0; n < AIN_RECEIVERS; ++n) {
        ain_receive(in, n, source, gone);
    }
    out->output |= ain_status(in) != before ? AIN_CHANGED : 0;
    in->source = source & AIN_QUIET ? 0 : source;
    if (ain_running(bus)) {
        in->phase += (gone < 1000000000 ? gone : 1000000000) * AIN_RATE;
        uint32_t bytes = in->phase / 1000000000 * 4, ring = aud_ring(bus, AIN_STREAM);
        uint32_t length = (sx7_get(bus, AIN_STREAM + AUD_LENGTH, 4) & 0xffffff) << 4;
        uint8_t *start = in->ram + ((sx7_get(bus, AIN_STREAM + AUD_START, 4) & 0xffffff) << 4);
        uint16_t route = in->processor[AIN_ROUTE];
        in->phase %= 1000000000;
        for (uint32_t i = 0; i < bytes; i += 4) {
            uint16_t left = ain_sample(in, route >> 8), right = ain_sample(in, route & 255);
            uint8_t frame[] = {left, left >> 8, right, right >> 8};
            memcpy(start + in->position, frame, 4);
            in->position = (in->position + 4) % ring;
            in->tone = (in->tone + 1) % AIN_PERIOD;
        }
        if (length && in->since + bytes >= length) {
            out->bridge |= AIN_FILLED;
        }
        in->since = length ? (in->since + bytes) % length : 0;
    }
    in->coded.deaf = in->source && !in->receivers[AIN_SECOND].heard;
    cod_tick(&in->coded, in->ram, out, bus, in->source >> 8, gone < 1000000000 ? gone : 1000000000);
    ain_publish(in, bus);
    sx7_put(bus, AUD_OUTPUT, 4, out->output);
    sx7_put(bus, AUD_BRIDGE_ST, 4, out->bridge);
    return (out->output & ~output) || (out->bridge & ~bridge);
}

/* Bring a scheduled poll forward to the next interrupt, never back. */
static inline int64_t ain_deadline(const SX7AudioIn *in, uint8_t *bus, int64_t wake)
{
    uint32_t length = (sx7_get(bus, AIN_STREAM + AUD_LENGTH, 4) & 0xffffff) << 4;
    int64_t coded = cod_wait(&in->coded, bus);
    wake = coded && in->last + coded < wake ? in->last + coded : wake;
    for (unsigned n = 0; n < AIN_RECEIVERS; ++n) {
        int64_t settled = in->last + in->receivers[n].settle;
        wake = in->receivers[n].settle && settled < wake ? settled : wake;
    }
    if (!ain_running(bus) || length <= in->since) {
        return wake;
    }
    uint64_t frames = (length - in->since + 3) / 4;
    int64_t due = in->last + (frames * 1000000000 - in->phase + AIN_RATE - 1) / AIN_RATE;
    return due < wake ? due : wake;
}

/* Apply a 32-bit store after the caller has caught up and written the
 * bus page. AIN_STATUS and the write pointer are read only. */
static inline void ain_write(SX7AudioIn *in, uint8_t *bus, uint32_t reg, uint32_t value)
{
    if (reg == AIN_STREAM + AUD_FLUSH && (value & 1)) {
        in->position = in->since = 0;
    }
    cod_write(&in->coded, bus, reg, value);
    if (reg == AIN_STATUS || reg - AIN_STREAM < 0x40) {
        ain_publish(in, bus);
    }
}

/* Registers whose value depends on the time of the access, besides those
 * of aud_register. */
static inline bool ain_register(uint32_t reg)
{
    return reg - AIN_STREAM < 0x80; /* streams 0 and 1 */
}

#endif
