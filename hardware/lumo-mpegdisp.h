/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Field timing and interrupts of the two engines that scan out decoded
 * video ("MpegDisp" in the stock AV firmware). Channel 0 is the main
 * picture and channel 1 the second one. The AV core owns one SX7MpegDisp.
 * Every call holds the device lock and uses virtual nanoseconds.
 *
 * The firmware writes the raster totals, a pixel clock selection and an
 * interlace flag, then sets START. From then on each field raises the
 * channel's input, 18 or 26, and the firmware releases the previous frame
 * and queues the next one from that interrupt. Nothing else moves
 * playback forward. The input is a latch in the interrupt controller,
 * cleared by a one written to its pending register. Fields that pass
 * before the clear merge into one event. The firmware never clears START:
 * it stops playback by masking the input, so a channel keeps running.
 *
 * Register meanings and both clock families come from the stock
 * firmware's use: its own tables give the nominal rate for every mode. A
 * set polarity bit means that the bottom field is on screen: a stock guest
 * then has the address of the frame's second line in the register, and that
 * of the first line otherwise. The first polarity after START is an
 * assumption. The joint start of both channels for dual-layer
 * HDR (0xc4, 0xd0) is not modeled. This header reads no frame memory.
 * The AV core forwards channel 0's addresses and polarity at each field
 * through avd_scan (hardware/lumo-avd.h). The first of four address slots
 * names the present field and the others the three before it. They are for the
 * TV's de-interlacer, modeled in hardware/avd-fields.h. The display core reads channel 0's
 * raster as well, to time its capture input (hardware/lumo-feed.h) and to
 * count the lines of that input (hardware/lumo-panel.h). */
#ifndef LUMO_MPEGDISP_H
#define LUMO_MPEGDISP_H

#include <stdbool.h>
#include <stdint.h>

#define MPD_PORT      0x10013000u
#define MPD_STRIDE    0x100u
#define MPD_CHANNELS  2u
#define MPD_RUN       0x80u
#define MPD_PENDING   0x10010124u
#define MPD_FIELD     8u
enum { /* offsets in one channel */
    MPD_COLUMNS = 0x00, MPD_ROWS = 0x04, MPD_START = 0x20,
    MPD_INTERLACED = 0x24, MPD_LUMA = 0x30, MPD_CHROMA = 0x40, MPD_BLANK = 0x50,
    MPD_FAMILY = 0xa0, MPD_SHIFT = 0xa4,
};

typedef struct {
    int64_t next[MPD_CHANNELS]; /* zero while the raster is not running */
    uint64_t latched;           /* interrupt inputs, by input number */
} SX7MpegDisp;

static inline unsigned mpd_input(unsigned channel)
{
    return 18 + 8 * channel;
}

static inline uint32_t mpd_polarity(unsigned channel)
{
    return MPD_PORT + 0xe8 + 12 * channel;
}

/* The raster of a running channel: the pixels of a frame, blanking
 * included, and the pixel clock. False if it is stopped or unusable. */
static inline bool mpd_raster(uint8_t *bus, unsigned channel, uint64_t *pixels, uint32_t *hz)
{
    uint32_t base = MPD_PORT + channel * MPD_STRIDE;
    uint32_t columns = sx7_get(bus, base + MPD_COLUMNS, 4);
    uint32_t rows = sx7_get(bus, base + MPD_ROWS, 4);
    uint32_t family = sx7_get(bus, base + MPD_FAMILY, 4);
    uint32_t shift = sx7_get(bus, base + MPD_SHIFT, 4);
    if (!(sx7_get(bus, base + MPD_START, 4) & MPD_RUN) || !columns || columns > 0xffff ||
        !rows || rows > 0xffff || family > 1 || shift > 2) {
        return false;
    }
    *hz = (family ? 148500000u : 27000000u) >> shift;
    *pixels = (uint64_t)columns * rows;
    return true;
}

static inline bool mpd_interlaced(uint8_t *bus, unsigned channel)
{
    return sx7_get(bus, MPD_PORT + channel * MPD_STRIDE + MPD_INTERLACED, 4) & 1;
}

/* Whether the bottom field of an interlaced frame is on screen. */
static inline bool mpd_bottom(uint8_t *bus, unsigned channel)
{
    return sx7_get(bus, mpd_polarity(channel), 4) & MPD_FIELD;
}

/* Nanoseconds per field, or zero for a stopped or unusable raster. */
static inline int64_t mpd_period(uint8_t *bus, unsigned channel)
{
    uint64_t pixels;
    uint32_t hz;
    if (!mpd_raster(bus, channel, &pixels, &hz)) {
        return 0;
    }
    return pixels * 1000000000u / hz >> mpd_interlaced(bus, channel);
}

/* Catch up with every field boundary at or before now. Returns true when
 * an input was newly latched. A late poll keeps the original phase. */
static inline bool mpd_tick(SX7MpegDisp *d, uint8_t *bus, int64_t now)
{
    bool raised = false;
    for (unsigned channel = 0; channel < MPD_CHANNELS; ++channel) {
        int64_t period = mpd_period(bus, channel);
        if (!period || !d->next[channel]) {
            d->next[channel] = period ? now + period : 0;
            continue;
        }
        if (now < d->next[channel]) {
            continue;
        }
        int64_t fields = (now - d->next[channel]) / period + 1;
        d->next[channel] += fields * period;
        uint32_t field = sx7_get(bus, mpd_polarity(channel), 4);
        if (!mpd_interlaced(bus, channel)) {
            field &= ~MPD_FIELD;
        } else if (fields & 1) {
            field ^= MPD_FIELD;
        }
        sx7_put(bus, mpd_polarity(channel), 4, field);
        uint64_t input = 1ull << mpd_input(channel);
        raised |= !(d->latched & input);
        d->latched |= input;
    }
    return raised;
}

/* Bring a scheduled poll forward to the next field, never back. */
static inline int64_t mpd_deadline(const SX7MpegDisp *d, int64_t now, int64_t wake)
{
    for (unsigned channel = 0; channel < MPD_CHANNELS; ++channel) {
        if (d->next[channel] > now && d->next[channel] < wake) {
            wake = d->next[channel];
        }
    }
    return wake;
}

/* A store of any width to the pending register clears only its ones. */
static inline void mpd_ack(SX7MpegDisp *d, uint32_t reg, uint32_t value)
{
    if ((reg & ~3u) == MPD_PENDING) {
        d->latched &= ~(uint64_t)(value << (reg & 3) * 8);
    }
}

#endif
