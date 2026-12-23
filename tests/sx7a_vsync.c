/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Drive the SX7A mixer's interrupt pins with synthetic register writes.
 *
 * The first part gives every source the picture's frames. A frame can land
 * between two guest clear strobes there. The second part gives the menu
 * layer a raster of its own and takes the picture's period from the panel,
 * so two sources with different rates share the line. Page switches are in
 * tests/sx7_mixer.c. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../hardware/lumo-clock.h"

typedef struct {
    _Alignas(8) uint8_t video[0x7000];
    uint8_t registers[4 * 4096];
    unsigned irq[160];
    SX7Scan picture, menu;
} SX7;

static SX7 s;
static unsigned edges;
static int64_t now;
static unsigned time_reads;
enum { QEMU_CLOCK_VIRTUAL };

static int64_t qemu_clock_get_ns(unsigned clock)
{
    assert(clock == QEMU_CLOCK_VIRTUAL);
    time_reads++;
    return now;
}

static void qemu_irq_pulse(unsigned line)
{
    assert(line == 116);
    edges++;
}

/* Every register page has cells of its own, so a wrong address shows. */
static uint8_t *cell(uint8_t *bank, uint32_t at, unsigned size)
{
    assert((size == 1 || size == 4) && !(at % size));
    if (bank == s.video) {
        assert(at <= sizeof(s.video) - size);
        return bank + at;
    }
    assert(bank == s.registers);
    const uint32_t pages[] = {0xf9080, 0xf9540, 0xf9541, 0xf500e};
    for (unsigned i = 0; i < 4; ++i) {
        if (at >> 12 == pages[i]) {
            return bank + 4096 * i + (at & 4095);
        }
    }
    assert(!"unexpected register");
    return NULL;
}

static uint32_t sx7_get(uint8_t *bank, uint32_t at, unsigned size)
{
    uint32_t word = 0;
    memcpy(&word, cell(bank, at, size), size);
    return word;
}

static void sx7_put(uint8_t *bank, uint32_t at, unsigned size, uint32_t word)
{
    memcpy(cell(bank, at, size), &word, size);
}

#include "../hardware/lumo-blend.h"

static void control(uint32_t value)
{
    blend_write(&s, BLEND_MASK, value);
    sx7_put(s.registers, BLEND_MASK, 4, value);
}

static uint32_t status(void)
{
    return sx7_get(s.registers, BLEND_STATUS, 1);
}

static uint32_t report(uint32_t at)
{
    return sx7_get(s.video, at, 4);
}

static void start(void)
{
    s = (SX7){0};
    s.irq[116 - 32] = 116;
    edges = time_reads = 0;
}

static void timing(void)
{
    sx7_put(s.registers, TIMING_BASE + 0x34, 4, 2200);
    sx7_put(s.registers, TIMING_BASE + 0x38, 4, 1125);
    sx7_put(s.registers, TIMING_BASE + 0x3c, 4, 1920);
    sx7_put(s.registers, TIMING_BASE + 0x40, 4, 1080);
}

static void check_shared_frames(void)
{
    start();
    control(0xc00);
    blend_tick(&s, 0);
    assert(!edges);
    assert(!report(BLEND_BOUNDARIES));
    timing();
    blend_tick(&s, 16666667);
    blend_tick(&s, 33333333);
    assert(edges == 1 && status() == 12);

    /* Acknowledge source 3, then a new frame arrives before source 2. */
    control(0x80c00);
    control(0xc00);
    assert(status() == 4);
    blend_tick(&s, 33333334);
    control(0x40c00);
    control(0xc00);
    assert(edges == 2 && status() == 8);
    blend_tick(&s, 50000000);
    assert(edges == 3 && status() == 12);
    assert(report(BLEND_BOUNDARIES) == 3);
    assert(report(BLEND_PULSES) == 3);
    assert(report(BLEND_PENDING) == 2);
    for (unsigned i = 0; i < 8; ++i) {
        bool active = i == 2 || i == 3;
        assert(report(BLEND_SOURCES + 4 * i) == (active ? 3u : 0u));
        assert(report(BLEND_CLEARS + 4 * i) == (active ? 1u : 0u));
    }

    /* A held clear and a masked mixer cannot generate new interrupts. */
    control(0xc0c00);
    blend_tick(&s, 66666667);
    assert(edges == 3 && !status());
    control(0);
    blend_tick(&s, 83333334);
    assert(edges == 3 && !status());
    control(0x800);
    assert(report(BLEND_BOUNDARIES) == 5);
    assert(report(BLEND_PULSES) == 3);
    assert(report(BLEND_CLEARS + 12) == 2);
    blend_tick(&s, 100000000);
    assert(edges == 4 && status() == 8);
    blend_tick(&s, 500125000);
    assert(edges == 5 && s.picture.next == 516666667);
    assert(report(BLEND_SKIPPED) == 23);
    blend_tick(&s, 516666666);
    assert(edges == 5);

    /* A late timer must not reorder a frame edge after an MMIO access.
     * Exercise the status, both plane banks and a timing change. */
    now = 524000000;
    sx7a_mixer_access(&s, 0xf5027004);
    assert(!time_reads && edges == 5);
    sx7a_mixer_access(&s, 0xf9500020);
    assert(time_reads == 1 && edges == 6 && s.picture.next == 533333334);
    sx7a_mixer_access(&s, BLEND_STATUS);
    blend_tick(&s, now);
    assert(edges == 6);
    now = 533333334;
    sx7a_mixer_access(&s, 0xf9540858);
    assert(edges == 7);
    now = 550000000;
    sx7a_mixer_access(&s, BLEND_MASK);
    control(0);
    assert(edges == 8);
    now = 566666667;
    sx7a_mixer_access(&s, TIMING_BASE + 0x40);
    assert(edges == 8 && s.picture.next == 583333334);
    assert(report(BLEND_TIME_MS) == 566);
    assert(report(BLEND_PULSES) == edges);
    assert(report(BLEND_SOURCES + 8) == 3);
    assert(report(BLEND_SOURCES + 12) == 8);
    assert(report(BLEND_MMIO) == 4);
    assert(report(BLEND_SKIPPED) == 23);
    assert(report(BLEND_RATES) == 60000 && !report(BLEND_RATES + 4));
    /* Byte enables must not replay a clear strobe from another lane. */
    sx7_put(s.registers, BLEND_STATUS, 1, 0x0c);
    blend_write(&s, BLEND_MASK + 1, 0xff);
    blend_write(&s, BLEND_MASK + 3, 0xff);
    blend_write(&s, BLEND_MASK + 6, 0x0c);
    assert(status() == 0x0c);
    blend_write(&s, BLEND_MASK + 2, 8);
    assert(status() == 4);
    blend_write(&s, BLEND_MASK + 2, 0xff04);
    assert(!status());
    assert(report(BLEND_CLEARS + 8) == 3);
    assert(report(BLEND_CLEARS + 12) == 3);
}

static void publish(uint64_t period)
{
    memcpy(s.video + PANEL_PERIOD, &period, sizeof(period));
}

/* Lines and pixels are totals, the selector one of the PLL's four. */
static void menu_raster(unsigned lines, unsigned pixels, unsigned selector)
{
    sx7_put(s.registers, MENU_GLOBAL, 4, MENU_ENABLE);
    sx7_put(s.registers, MENU_LINES, 4, 0x04000000 | (lines - 1));
    sx7_put(s.registers, MENU_PIXELS, 4, 0x04000000 | (pixels - 1));
    /* The neighbouring bits belong to the panel's clock. */
    sx7_put(s.registers, MENU_CLOCK, 1, 0x18 | selector << 1);
}

/* Wake like the board's timer: every 200 us or at the next edge. The
 * handler clears the sources that it finds, one strobe for each. */
static void run(int64_t from, int64_t until, unsigned *both)
{
    for (int64_t at = from; at < until;) {
        unsigned before = edges;
        blend_tick(&s, at);
        uint32_t seen = status();
        if (edges != before) {
            assert(seen && !(seen & ~12u));
            *both += seen == 12;
            control(0xc00 | (seen & 8) << 16);
            control(0xc00 | (seen & 4) << 16);
            control(0xc00);
        }
        assert(!status());
        int64_t wake = sx7a_after_ns(at, SX7A_POLL_NS);
        wake = sx7a_earlier(at, wake, s.picture.next);
        at = sx7a_earlier(at, wake, s.menu.next);
    }
}

static void check_two_rasters(void)
{
    const int64_t span = INT64_C(100000000000);
    const uint64_t pixel = sx7a_pixel_units(2); /* 148.5 MHz */
    const uint64_t menu = 2200 * 1126 * pixel; /* 59.9467 Hz */
    const uint64_t rates[] = {2208 * 1402 * pixel, SX7A_SCAN_60}; /* 47.971 Hz */
    for (unsigned i = 0; i < 2; ++i) {
        unsigned both = 0;
        start();
        timing();
        control(0xc00);
        publish(rates[i]);
        menu_raster(1126, 2200, 3);
        run(0, span, &both);
        /* The picture's first frame is at zero, the menu's one frame later.
         * An edge at the very end of the span is not served any more. */
        uint32_t own = ((uint64_t)span * SX7A_SCAN_UNITS - 1) / menu;
        uint32_t frames = ((uint64_t)span * SX7A_SCAN_UNITS - 1) / rates[i] + 1;
        assert(own == 5994 && frames == (i ? 6000u : 4798u));
        assert(report(BLEND_SOURCES + 8) == own && report(BLEND_CLEARS + 8) == own);
        assert(report(BLEND_SOURCES + 12) == frames && report(BLEND_CLEARS + 12) == frames);
        assert(report(BLEND_BOUNDARIES) == frames);
        assert(edges == own + frames && report(BLEND_PULSES) == edges);
        assert(!report(BLEND_PENDING) && !report(BLEND_SKIPPED));
        assert(both < 5);
        assert(report(BLEND_RATES) == (i ? 60000u : 47971u));
        assert(report(BLEND_RATES + 4) == 59947);
    }

    /* Both edges can be due at one instant. Neither may lose its bit. */
    int64_t at = span + 100000000;
    unsigned before = edges;
    s.picture.next = s.menu.next = at;
    blend_tick(&s, at - 1);
    assert(edges == before && !status());
    blend_tick(&s, at);
    assert(edges == before + 2 && status() == 12 && !report(BLEND_PENDING));

    /* A late callback serves one edge of each and keeps both phases. */
    int64_t late = at + 1000000000;
    blend_tick(&s, late);
    assert(edges == before + 4 && report(BLEND_PENDING) == 2);
    assert(report(BLEND_SKIPPED) == 59);
    assert(s.picture.next > late && s.menu.next > late);
    assert(s.menu.next == at + (int64_t)((menu * 60 + SX7A_SCAN_UNITS - 1) / SX7A_SCAN_UNITS));
}

static void check_menu_setup(void)
{
    start();
    timing();
    control(0xc00);
    blend_tick(&s, 0);
    assert(edges == 1 && status() == 12);
    control(0xc0c00);
    control(0xc00);

    /* Rasters that no driver could have finished. The menu's source stays
     * with the picture until the block has a rate of its own. */
    menu_raster(1126, 2200, 0);
    blend_tick(&s, 1);
    assert(!s.menu.next && !report(BLEND_RATES + 4));
    menu_raster(1, 2200, 3);
    blend_tick(&s, 2);
    assert(!s.menu.next);
    menu_raster(1126, 2200, 3);
    sx7_put(s.registers, MENU_GLOBAL, 4, 0x00400000);
    blend_tick(&s, 3);
    assert(!s.menu.next);
    blend_tick(&s, 16666667);
    assert(edges == 2 && status() == 12);
    control(0xc0c00);
    control(0xc00);

    /* Either 148.5 MHz selector will do. The first frame is a whole one. */
    menu_raster(1126, 2200, 2);
    blend_tick(&s, 20000000);
    assert(edges == 2 && s.menu.next == 20000000 + 16681482);
    assert(report(BLEND_RATES + 4) == 59947);
    blend_tick(&s, 33333334);
    assert(edges == 3 && status() == 8);
    blend_tick(&s, s.menu.next);
    assert(edges == 4 && status() == 12);

    /* A new period from the panel starts at the edge already pending. */
    publish(SX7A_SCAN_60 * 5 / 4);
    blend_tick(&s, 40000000);
    assert(s.picture.next == 50000000 && report(BLEND_RATES) == 60000);
    blend_tick(&s, 50000000);
    assert(s.picture.next == 50000000 + 20833334 && report(BLEND_RATES) == 48000);

    /* Writing the clock's byte cannot overtake an edge that was due. */
    now = s.menu.next;
    unsigned before = edges;
    sx7a_mixer_access(&s, MENU_CLOCK - 2);
    assert(edges == before + 1 && report(BLEND_MMIO) == 1);
    sx7a_mixer_access(&s, MENU_CLOCK + 2);
    assert(edges == before + 1 && time_reads == 1);

    /* Without the block both sources follow the picture again. */
    control(0xc0c00);
    control(0xc00);
    sx7_put(s.registers, MENU_GLOBAL, 4, 0);
    before = edges;
    blend_tick(&s, s.picture.next);
    assert(edges == before + 1 && status() == 12);
    assert(!s.menu.next && !report(BLEND_RATES + 4));
}

int main(void)
{
    check_shared_frames();
    check_two_rasters();
    check_menu_setup();
    return 0;
}
