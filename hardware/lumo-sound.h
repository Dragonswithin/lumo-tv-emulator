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
 * behind by SND_FRAMES has lost samples.
 *
 * On the TV these samples still pass through the audio processor on their
 * way to the amplifier. Its volume is where the stock software applies the
 * viewer's setting, so snd_volume adds it to the header for the host to
 * apply. Equalizer, surround and the rest of its sound processing are not
 * modeled. Register meanings come from the stock firmware's module table.
 *
 * Samples of 3 or 4 bytes are assumed to be left-justified. Only the first
 * two channels of a wider ring are copied, and one channel is doubled. */
#ifndef LUMO_SOUND_H
#define LUMO_SOUND_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define SND_PAGE   0x40000u          /* words: rate in Hz, frames written, gains */
#define SND_RING   0x41000u
#define SND_FRAMES 32768u            /* a power of two */

/* Audio processor registers: the volume of both speakers and a trim for
 * each. Bits 15:6 hold a signed gain in quarter decibels. */
#define SND_VOLUME  0x0050u
#define SND_TRIM(k) (0x0052u + (k))

typedef struct {
    const uint8_t *ram;              /* the first 256 MiB of guest RAM */
    uint8_t *page;                   /* sx7video, or NULL */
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
        __atomic_store_n((uint32_t *)(s->page + SND_PAGE) + 2, word, __ATOMIC_RELAXED);
    }
}

static inline void snd_play(const SX7Sound *s, const SX7AudioRun *r)
{
    if (!s->page || !snd_valid(r)) {
        return;
    }
    uint32_t *head = (uint32_t *)(s->page + SND_PAGE), count = head[1];
    for (uint32_t i = 0; i < r->frames; ++i, ++count) {
        uint8_t *out = s->page + SND_RING + 4 * (count % SND_FRAMES);
        for (unsigned k = 0; k < 2; ++k) {
            /* The top two bytes of a little-endian sample. */
            unsigned sample = i * r->channels + (k && r->channels > 1);
            uint16_t value = snd_half(s->ram, r, sample * r->bytes + r->bytes - 2);
            out[2 * k] = value;
            out[2 * k + 1] = value >> 8;
        }
    }
    __atomic_store_n(head, r->rate, __ATOMIC_RELAXED);
    __atomic_store_n(head + 1, count, __ATOMIC_RELEASE);
}

#endif
