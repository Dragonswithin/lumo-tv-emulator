/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The four delay lines between the audio processor and its outputs, for the
 * host's copies of the sound only.
 *
 * A line keeps samples in guest RAM and hands them back a set number of
 * samples later. The AV core owns the length and the run bits. The audio
 * processor's routes decide whether a line is in the way: an output is
 * delayed when its route names one of the line's outputs as its source. The
 * stock firmware puts line 0 before the speakers and line 1 before the PCM
 * of the optical socket. The other two serve outputs that the M60-D1 lacks.
 *
 * hardware/lumo-sound.h and hardware/lumo-spdif.h call dly_ahead before they
 * copy frames and then write each frame that far ahead of their frame count.
 * A reader takes only frames before the count, so it gets every frame late
 * by the delay. A new length starts with silence, as the firmware stops,
 * flushes and restarts a line for it.
 *
 * Registers, limits and source numbers come from the stock firmware. So does
 * the unit: it converts milliseconds at 48.768 samples each, whatever the
 * rate of the sound. That this is the processor's own clock, and that a line
 * which does not run passes its samples on at once, are assumptions. The
 * model caps a delay at DLY_MOST frames, 512 ms at 48 kHz. The stock Lip
 * Sync slider asks for at most 394 ms. Not modeled: the
 * rings in guest RAM, their pointers and their error bits. */
#ifndef LUMO_DELAY_H
#define LUMO_DELAY_H

#include <stdint.h>
#include <string.h>

#define DLY_CONTROL   0x11002054u              /* two bits per line, line 0 on top, 3 runs */
#define DLY_LENGTH(n) (0x11002058u + 4 * (n))  /* samples in bits 16:0 */
#define DLY_LINES     4u
#define DLY_MODE      0x0034u                  /* audio processor: bit 15 enables all lines */
#define DLY_CLOCK     48768u                   /* samples per second */
#define DLY_MOST      24576u                   /* frames, three quarters of a host ring */

/* The delay that a copy has applied since its last silence. */
typedef struct {
    uint32_t samples, rate, frames;
} SX7Delay;

/* The line that a source number of the audio processor belongs to, or
 * DLY_LINES. Line 0 has eight channels and the others two. */
static inline unsigned dly_line(unsigned source)
{
    return source - 0x2e < 8 ? 0 : source - 0xae < 6 ? 1 + (source - 0xae) / 2 : DLY_LINES;
}

/* Samples of delay before an output whose route register has its left
 * source in the high byte. */
static inline uint32_t dly_samples(uint8_t *bus, const uint16_t *processor, unsigned route)
{
    unsigned line = dly_line(processor[route] >> 8);
    if (line == DLY_LINES || !(processor[DLY_MODE] & 0x8000) ||
        (sx7_get(bus, DLY_CONTROL, 4) >> (30 - 2 * line) & 3) != 3) {
        return 0;
    }
    return sx7_get(bus, DLY_LENGTH(line), 4) & 0x1ffff;
}

/* Frames to write ahead of count in a ring of size four-byte frames. The
 * firmware trims its sample clocks, so a small change of the rate keeps the
 * number of frames. */
static inline uint32_t dly_ahead(SX7Delay *d, uint32_t samples, uint32_t rate,
                                 uint8_t *ring, uint32_t size, uint32_t count)
{
    uint32_t drift = rate > d->rate ? rate - d->rate : d->rate - rate;
    if (samples != d->samples || (samples && drift > d->rate / 100)) {
        uint64_t frames = ((uint64_t)samples * rate + DLY_CLOCK / 2) / DLY_CLOCK;
        *d = (SX7Delay){samples, rate, frames < DLY_MOST ? frames : DLY_MOST};
        for (uint32_t i = 0; i < d->frames; ++i) {
            memset(ring + 4 * ((count + i) % size), 0, 4);
        }
    }
    return d->frames;
}

#endif
