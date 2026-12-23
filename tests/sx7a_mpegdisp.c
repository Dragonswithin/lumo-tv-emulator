/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Field rates, interrupt latches and polarity of the decoded-video scan
 * engines in hardware/lumo-mpegdisp.h, with made-up register contents and
 * no QEMU, firmware or frame data. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

static uint8_t bus[0x200];

static uint8_t *cell(uint32_t reg, unsigned size)
{
    assert(size == 4 && !(reg & 3) && reg >= 0x10013000 && reg < 0x10013000 + sizeof(bus));
    return bus + (reg - 0x10013000);
}

static uint32_t sx7_get(uint8_t *base, uint32_t reg, unsigned size)
{
    uint32_t word;
    assert(base == bus);
    memcpy(&word, cell(reg, size), 4);
    return word;
}

static void sx7_put(uint8_t *base, uint32_t reg, unsigned size, uint32_t word)
{
    assert(base == bus);
    memcpy(cell(reg, size), &word, 4);
}

#include "../hardware/lumo-mpegdisp.h"

static void program(unsigned channel, uint32_t columns, uint32_t rows, uint32_t family,
                    uint32_t shift, uint32_t interlaced)
{
    uint32_t base = MPD_PORT + channel * MPD_STRIDE;
    sx7_put(bus, base + MPD_COLUMNS, 4, columns);
    sx7_put(bus, base + MPD_ROWS, 4, rows);
    sx7_put(bus, base + MPD_FAMILY, 4, family);
    sx7_put(bus, base + MPD_SHIFT, 4, shift);
    sx7_put(bus, base + MPD_INTERLACED, 4, interlaced);
    sx7_put(bus, base + MPD_START, 4, MPD_RUN);
}

static void check_rates(void)
{
    static const struct { uint32_t columns, rows, family, shift, interlaced; double hz; } modes[] = {
        {2200, 1125, 1, 0, 0, 60}, {2200, 1125, 1, 1, 0, 30}, {2200, 1125, 1, 1, 1, 60},
        {2640, 1125, 1, 0, 0, 50}, {5500, 1125, 1, 0, 0, 24}, {1650, 750, 1, 1, 0, 60},
        {864, 625, 0, 0, 0, 50}, {864, 625, 0, 1, 1, 50}, {2275, 1089, 1, 0, 0, 60000 / 1001.},
    };
    for (unsigned i = 0; i < sizeof(modes) / sizeof(*modes); ++i) {
        program(1, modes[i].columns, modes[i].rows, modes[i].family, modes[i].shift, modes[i].interlaced);
        double error = mpd_period(bus, 1) * modes[i].hz / 1e9 - 1;
        assert(error < 1e-5 && error > -1e-5);
    }
    program(0, 0, 1125, 1, 0, 0);
    assert(!mpd_period(bus, 0));
    program(0, 2200, 1u << 16, 1, 0, 0);
    assert(!mpd_period(bus, 0));
    program(0, 2200, 1125, 2, 0, 0);
    assert(!mpd_period(bus, 0));
    program(0, 2200, 1125, 1, 3, 0);
    assert(!mpd_period(bus, 0));
    program(0, 2200, 1125, 1, 0, 0);
    sx7_put(bus, MPD_PORT + MPD_START, 4, 0);
    assert(!mpd_period(bus, 0));
}

static void check_fields(void)
{
    SX7MpegDisp d = {0};
    memset(bus, 0, sizeof(bus));
    assert(!mpd_tick(&d, bus, 1000) && !d.next[0] && mpd_deadline(&d, 1000, 9000) == 9000);
    program(0, 2200, 1125, 1, 1, 1); /* 1080i, two fields per frame */
    int64_t period = mpd_period(bus, 0);
    int64_t start = 5000;
    assert(!mpd_tick(&d, bus, start) && d.next[0] == start + period && !d.latched);
    assert(mpd_deadline(&d, start, start + 2 * period) == start + period);
    assert(mpd_deadline(&d, start, start + 10) == start + 10);
    assert(!mpd_tick(&d, bus, start + period - 1));
    assert(mpd_tick(&d, bus, start + period) && d.latched == 1u << 18);
    assert(sx7_get(bus, mpd_polarity(0), 4) == MPD_FIELD);
    /* An unserviced field merges with the next, but the polarity and
     * phase still follow the raster. */
    assert(!mpd_tick(&d, bus, start + 2 * period + 77));
    assert(!sx7_get(bus, mpd_polarity(0), 4) && d.next[0] == start + 3 * period);
    mpd_ack(&d, MPD_PENDING, ~(1u << 18));
    mpd_ack(&d, MPD_PENDING - 4, ~0u);
    assert(d.latched == 1u << 18);
    mpd_ack(&d, MPD_PENDING + 2, 1u << 2); /* a byte store on lane 2 */
    assert(!d.latched);
    /* A long pause skips whole periods in one step. */
    assert(mpd_tick(&d, bus, start + 1002 * period + 5));
    assert(d.next[0] == start + 1003 * period && !sx7_get(bus, mpd_polarity(0), 4));

    /* The second channel has its own phase, input and polarity word. */
    program(1, 2200, 1125, 1, 0, 0);
    sx7_put(bus, mpd_polarity(1), 4, 0xf0 | MPD_FIELD);
    int64_t now = start + 1002 * period + 6;
    mpd_ack(&d, MPD_PENDING, 1u << 18);
    assert(!mpd_tick(&d, bus, now) && d.next[1] == now + mpd_period(bus, 1));
    now = d.next[1];
    mpd_tick(&d, bus, now);
    assert(d.latched & (1u << 26));
    assert(sx7_get(bus, mpd_polarity(1), 4) == 0xf0); /* progressive */

    /* Clearing START stops new fields and keeps a latched one. */
    sx7_put(bus, MPD_PORT + MPD_STRIDE + MPD_START, 4, 0);
    mpd_tick(&d, bus, now + 100);
    assert(!d.next[1] && (d.latched & (1u << 26)));
}

int main(void)
{
    check_rates();
    check_fields();
    return 0;
}
