/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host copy of the samples that the AV core's speaker output plays.
 *
 * hardware/lumo-audio.h calls snd_play for each run of audio frames that
 * its ring pointer passes. The guest's ring holds only a few hundredths
 * of a second and is soon overwritten, so the frames go into a longer
 * ring at SND_PAGE in the sx7video file, as 16-bit little-endian stereo.
 * sim/sound.py reads it. Nothing here affects the guest.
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

static inline void snd_play(const SX7Sound *s, uint32_t start, uint32_t ring, uint32_t position,
                            uint32_t frames, unsigned channels, unsigned bytes, uint32_t rate)
{
    uint32_t width = channels * bytes;
    if (!s->page || bytes < 2 || bytes > 4 || !channels || !ring ||
        (uint64_t)start + ring > 256u << 20) {
        return;
    }
    uint32_t *head = (uint32_t *)(s->page + SND_PAGE), count = head[1];
    for (uint32_t i = 0; i < frames; ++i, ++count) {
        uint8_t *out = s->page + SND_RING + 4 * (count % SND_FRAMES);
        for (unsigned k = 0; k < 2; ++k) {
            /* The top two bytes of a little-endian sample. */
            uint64_t at = position + (uint64_t)i * width + (k && channels > 1 ? bytes : 0) + bytes - 2;
            out[2 * k] = s->ram[start + at % ring];
            out[2 * k + 1] = s->ram[start + (at + 1) % ring];
        }
    }
    __atomic_store_n(head, rate, __ATOMIC_RELAXED);
    __atomic_store_n(head + 1, count, __ATOMIC_RELEASE);
}

#endif
