/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the panel converter says about the signal of the source that it shows:
 * its own input, HDMI 5, or the main chip.
 *
 * lumo-frcx.h fills its reply to 0x0506 here. The format numbers, the
 * states without a signal and the delay formula follow the converter's
 * program. A size without a number, such as every PC size, is reported with
 * the number 0 and its real size and rate, so a host must not take 0 for "no
 * signal". HDMI 5 comes from lumo-source.h, with its nominal rate, and the
 * main chip's picture from lumo-panel-raster.h. Bytes 1, 2 and 9 to 12 stay
 * 0. A TV had other values in some of them, whose meaning is not known. */
#ifndef LUMO_FRCX_TIMING_H
#define LUMO_FRCX_TIMING_H

#include "lumo-source.h"
#include "lumo-panel-raster.h"

#define FRCX_NO_SIGNAL 0x7fu
#define FRCX_UNSURE_WIDTH 0x0affu
#define FRCX_UNSURE_LINES 0x02ffu

static unsigned frcx_rate(uint32_t word)
{
    unsigned interval = sx7a_period(SX7A_MODE(word));
    return (sx7a_pixel_hz(word) + interval / 2) / interval;
}

static unsigned frcx_format(const SX7Timing *m)
{
    static const struct {
        uint16_t width, height;
        uint8_t number;
    } formats[] = {
        {640, 480, 0xc5}, {720, 480, 0x83}, {720, 576, 0x8f}, {1280, 720, 0x87},
        {1920, 1080, 0x9f}, {3840, 2160, 0x61}, {4096, 2160, 0x64},
    };
    if (m->flags & 1) {
        return m->width == 1920 ? 0x85 : 0;
    }
    for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
        if (m->width == formats[i].width && m->height == formats[i].height) {
            return formats[i].number;
        }
    }
    return 0;
}

/* FrcGetInputerSignal unpacks this 13-byte little-endian record. The lines
 * are those of a field for an interlaced signal, and byte 7 is 1 for it too.
 * While the receiver still measures a signal, the size is a fixed one. */
static void frcx_timing(uint8_t *data, uint32_t stable, uint32_t requested)
{
    unsigned width = FRCX_UNSURE_WIDTH, lines = FRCX_UNSURE_LINES;
    if (stable) {
        const SX7Timing *m = SX7A_MODE(stable);
        data[0] = frcx_format(m);
        width = m->width;
        lines = m->height >> (m->flags & 1);
        data[8] = frcx_rate(stable);
    } else if (!requested) {
        data[0] = FRCX_NO_SIGNAL;
        return;
    }
    data[3] = width;
    data[4] = width >> 8;
    data[5] = lines;
    data[6] = lines >> 8;
    data[7] = 1;
}

/* The same record for the main chip's picture. The converter has one number
 * for each of its two sizes. A rate between the usual ones is a signal that
 * it still measures. It needs some equal measurements in a row before it
 * reports a change, which is not modeled because their pace is not known. */
static void frcx_main_timing(uint8_t *data, SX7PanelSignal signal)
{
    if (!signal.width || !signal.rate) {
        frcx_timing(data, 0, signal.width);
        return;
    }
    data[0] = signal.width == 1920 ? 0x9f : 0x61;
    data[3] = signal.width & 255;
    data[4] = signal.width >> 8;
    data[5] = signal.height & 255;
    data[6] = signal.height >> 8;
    data[7] = 1;
    data[8] = signal.rate;
}

/* The converter's own delay in ms: its frame delay in thousandths of a
 * picture divided by the rate, and 10 more at 50 Hz. A TV said 85 ms at 60 Hz,
 * 10 ms there with low latency, and 7 ms at 120 Hz. The frame delays are those
 * that fit. Other rates are assumed to behave like 60 Hz, and 100 Hz and any
 * low latency there like 120 Hz. */
static unsigned frcx_latency(unsigned rate, bool low)
{
    unsigned delay = rate >= 100 ? 900 : low ? 625 : 5125;
    return rate ? delay / rate + (rate == 50 ? 10 : 0) : 0;
}

/* Color format that command 0x0503 stands for, as SX7A_COLOR() counts them
 * plus 1: RGB, 4:2:2, 4:4:4, 4:2:0. The converter compares the picture with
 * the main processor's list, also when HDMI 5 has the shorter one. */
static inline unsigned frcx_encoding(unsigned value, bool hdmi5)
{
    if (hdmi5) {
        return value == 1 ? 3 : value == 2 ? 2 : value == 4 ? 4 : 1;
    }
    return value == 1 || (value >= 8 && value <= 10) ? 3
         : value == 2 || (value >= 11 && value <= 13) ? 2
         : value == 3 || (value >= 14 && value <= 16) ? 4 : 1;
}

#endif
