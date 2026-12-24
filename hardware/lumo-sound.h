/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host copy of the samples that the AV core's speaker output plays.
 *
 * hardware/lumo-audio.h describes each run of audio frames that a ring
 * pointer passes as an SX7AudioRun and calls snd_play for the speakers' own.
 * The guest's ring holds only a few hundredths of a second and is soon
 * overwritten, so the frames go into a longer ring at SND_PAGE in the
 * sx7video file, as 16-bit little-endian stereo. sim/sound.py reads it.
 * hardware/lumo-spdif.h does the same for the optical socket with the run
 * and its accessors from here. Nothing here affects the guest.
 *
 * The header holds the sample rate and the number of frames written so
 * far, modulo 2^32. The frame count is stored last. A reader that falls
 * behind by SND_FRAMES has lost samples. The delay line of
 * hardware/lumo-delay.h that the speakers' route names is applied by writing
 * that many frames ahead of the count, which leaves the reader less room.
 *
 * On the TV these samples still pass through the audio processor on their
 * way to the amplifier. snd_play applies an approximation of its surround
 * sound and volume leveling with hardware/lumo-srs.h, then its tone control,
 * the viewer's equalizer, with hardware/lumo-tone.h. snd_volume adds the processor's
 * volume and the balance in its two trims to the header, for the host to
 * apply. snd_report publishes the registers of these stages for
 * sim/sound_path.py, which shows them, and of the parametric equalizers. Those
 * are not applied because they correct the TV's own speakers. Register meanings come from the stock
 * firmware's module table.
 *
 * Samples of 3 or 4 bytes are assumed to be left-justified. Only the first
 * two channels of a wider ring are copied, and one channel is doubled. */
#ifndef LUMO_SOUND_H
#define LUMO_SOUND_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "lumo-delay.h"
#include "lumo-srs.h"
#include "lumo-tone.h"

#define SND_PAGE   0x40000u          /* words, see below */
#define SND_RING   0x41000u
#define SND_FRAMES 32768u            /* a power of two */

enum {                               /* words at SND_PAGE */
    SND_RATE,                        /* Hz */
    SND_COUNT,                       /* frames written, modulo 2^32, stored last */
    SND_GAINS,                       /* two signed 16-bit gains in quarter decibels, left first */
    SND_DELAY,                       /* frames written ahead of the count */
    SND_LINES,                       /* DLY_CONTROL and the four DLY_LENGTH words */
    SND_STAGES = SND_LINES + 1 + DLY_LINES, /* number of register words, 0 without an AV core */
    SND_STAGE,                       /* register number in the high half, its value in the low */
};

/* Audio processor registers: the volume of both speakers and a trim for
 * each. Bits 15:6 hold a signed gain in quarter decibels. */
#define SND_VOLUME  0x0050u
#define SND_TRIM(k) (0x0052u + (k))
#define SND_ROUTE   0x0020u          /* sources of the speakers, left on top */

/* What snd_report publishes: the routes of both outputs, the inputs of each
 * stage that a route can lead back to, and the settings of the tone control,
 * the SRS programs and the parametric equalizers. sim/sound_path.py names them. */
static const uint16_t snd_stages[] = {
    SND_ROUTE, 0x000d, DLY_MODE, 0x0036, 0x004d, 0x004e, 0x004f,
    0x0050, 0x0052, 0x0053, 0x0059, 0x005a, 0x8052, 0x8053, 0x8059, 0x805a,
    0x8062, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x8064, 0x8066,
    0x0077, 0x007c, 0x0168,
    0x8071, 0x8073, 0x8075, 0x8100, 0x8102, 0x8104,
    0x010c, 0xe205, 0x010f, 0xe107,
    0x0090, 0x8090, 0x0091, 0x0092, 0x0093, 0x0094, 0x0095,
    0x8091, 0x8092, 0x8093, 0x8094, 0x8095,
    0x0096, 0x8096, 0x0097, 0x0098, 0x0099, 0x009a, 0x009b,
    0x8097, 0x8098, 0x8099, 0x809a, 0x809b,
};

typedef struct {
    const uint8_t *ram;              /* the first 256 MiB of guest RAM */
    uint8_t *page;                   /* sx7video, or NULL */
    SX7Delay delay;                  /* both as applied to the copy */
    SX7Srs srs;
    SX7Tone tone;
} SX7Sound;

/* Frames that an output reads from its ring in one go. They are at most one
 * burst of 65,535 frames of 60 bytes, so an offset in a run fits 32 bits. */
typedef struct {
    uint32_t start, ring;            /* address and length of the ring in bytes */
    uint32_t position;               /* of the first frame, in bytes from start */
    uint32_t frames, rate;           /* the rate in Hz */
    unsigned channels, bytes;        /* samples in a frame, bytes in a sample */
} SX7AudioRun;

/* Whether the samples have a known size and lie in the first 256 MiB. */
static inline bool snd_valid(const SX7AudioRun *r)
{
    return r->bytes >= 2 && r->bytes <= 4 && r->channels && r->ring &&
           (uint64_t)r->start + r->ring <= 256u << 20;
}

/* The 16 bits at this byte offset of a valid run, which can wrap in the ring. */
static inline uint16_t snd_half(const uint8_t *ram, const SX7AudioRun *r, uint32_t offset)
{
    uint32_t at = r->position + offset;
    return ram[r->start + at % r->ring] | ram[r->start + (at + 1) % r->ring] << 8;
}

/* Publish the gain of each channel in quarter decibels, 16 bits signed,
 * the left one in the low half. */
static inline void snd_volume(const SX7Sound *s, const uint16_t *processor)
{
    int volume = (int16_t)processor[SND_VOLUME] >> 6;
    uint32_t word = 0;
    for (unsigned k = 0; k < 2; ++k) {
        word |= (uint32_t)(uint16_t)(volume + ((int16_t)processor[SND_TRIM(k)] >> 6)) << 16 * k;
    }
    if (s->page) {
        __atomic_store_n((uint32_t *)(s->page + SND_PAGE) + SND_GAINS, word, __ATOMIC_RELAXED);
    }
}

/* Publish the state of the sound processing behind the copied samples. */
static inline void snd_report(const SX7Sound *s, uint8_t *bus, const uint16_t *processor)
{
    if (!s->page) {
        return;
    }
    uint32_t *out = (uint32_t *)(s->page + SND_PAGE);
    unsigned stages = sizeof(snd_stages) / sizeof(*snd_stages);
    for (unsigned i = 0; i <= DLY_LINES; ++i) {
        __atomic_store_n(out + SND_LINES + i, sx7_get(bus, DLY_CONTROL + 4 * i, 4), __ATOMIC_RELAXED);
    }
    for (unsigned i = 0; i < stages; ++i) {
        uint32_t word = (uint32_t)snd_stages[i] << 16 | processor[snd_stages[i]];
        __atomic_store_n(out + SND_STAGE + i, word, __ATOMIC_RELAXED);
    }
    __atomic_store_n(out + SND_STAGES, stages, __ATOMIC_RELEASE);
}

/* Copy a run whose frames leave the speakers this many samples later. The
 * effects apply if the audio processor's registers are given. */
static inline void snd_play(SX7Sound *s, const SX7AudioRun *r, const uint16_t *processor, uint32_t delay)
{
    if (!s->page || !snd_valid(r)) {
        return;
    }
    uint32_t *head = (uint32_t *)(s->page + SND_PAGE), count = head[SND_COUNT];
    uint8_t *ring = s->page + SND_RING;
    if (processor) {
        srs_setup(&s->srs, processor, SND_ROUTE, r->rate);
        ton_setup(&s->tone, processor, SND_ROUTE, r->rate);
    }
    uint32_t ahead = dly_ahead(&s->delay, delay, r->rate, ring, SND_FRAMES, count);
    for (uint32_t i = 0; i < r->frames; ++i, ++count) {
        uint8_t *out = ring + 4 * ((count + ahead) % SND_FRAMES);
        int16_t frame[2];
        for (unsigned k = 0; k < 2; ++k) {
            /* The top two bytes of a little-endian sample. */
            unsigned sample = i * r->channels + (k && r->channels > 1);
            frame[k] = snd_half(s->ram, r, sample * r->bytes + r->bytes - 2);
        }
        srs_apply(&s->srs, frame);
        for (unsigned k = 0; k < 2; ++k) {
            uint16_t value = ton_apply(&s->tone, k, frame[k]);
            out[2 * k] = value;
            out[2 * k + 1] = value >> 8;
        }
    }
    __atomic_store_n(head + SND_DELAY, ahead, __ATOMIC_RELAXED);
    __atomic_store_n(head + SND_RATE, r->rate, __ATOMIC_RELAXED);
    __atomic_store_n(head + SND_COUNT, count, __ATOMIC_RELEASE);
}

#endif
