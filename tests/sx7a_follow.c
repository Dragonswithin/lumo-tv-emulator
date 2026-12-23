/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the rate that the M60-D1's display settles at with each input.
 *
 * hardware/lumo-panel.h counts lines and runs the totals that it is given.
 * The stock display firmware closes the loop, so this file has a stand-in
 * for it, written from what the firmware does and not from its code:
 *
 * - With an accepted signal it holds processor A in phase with the input
 *   while the count lies within the limits, and programs 2,340 rows if not.
 * - On HDMI 5 and without a signal it leaves processor A's total alone.
 *   A change of source sets that to 2,341 rows.
 * - The panel follows processor A in every case.
 *
 * The limits are the numbers that the stock firmware programs for each input
 * (docs/STARTUP.md, "Interlaced line limits"). How strongly the stand-in
 * corrects the phase is its own choice. The inputs are synthetic. The exact
 * edges and the counts of progressive pictures are in sx7a_panel.c. */
#include <stdlib.h>
#include "sx7a_display.h"

#define SECOND INT64_C(1000000000)

/* When a raster's frames began. */
typedef struct {
    int64_t first, last;
    unsigned frames;
} Frames;

/* Processor A's limits are zero without an accepted signal. */
typedef struct {
    unsigned low, high;
    Frames proc, panel;
} Firmware;

static unsigned count_of(uint32_t base)
{
    return sx7_get(cells, base + 0x70, 4);
}

static void set_total(uint32_t reg, unsigned lines, unsigned columns)
{
    sx7_put(cells, reg, 4, ((lines - 1) << 16) | (columns - 1));
}

/* The next total of a raster: the count, and a quarter of the lines that its
 * frames are away from starting midway between two edges of what feeds it. */
static unsigned steer(uint32_t base, uint64_t line, int low, int high)
{
    int count = count_of(base);
    uint32_t ticks = sx7_get(cells, base + 0x68, 4) - sx7_get(cells, base + 0x64, 4);
    int late = ticks * 5ULL * SX7A_SCAN_UNITS / (2 * line);
    int next = count + (count / 2 - late) / 4;
    return next < low ? low : next > high ? high : next;
}

static void handle(const Firmware *f, unsigned edges)
{
    if (edges & PROC_EDGE && f->high) {
        unsigned rows = 2340;
        if (count_of(PROC_A) >= f->low && count_of(PROC_A) <= f->high) {
            rows = steer(PROC_A, 2200 * SX7A_PROCESSOR_UNITS, f->low, f->high);
        }
        set_total(PROC_A + 8, rows, 2200);
    }
    if (edges & PANEL_EDGE) {
        unsigned lines = steer(PANEL_RASTER, 2208 * sx7a_pixel_units(2), 1080, 1400);
        set_total(PANEL_TIMING, lines, 2208);
    }
}

static void note(Frames *seen, int64_t edge)
{
    seen->first = seen->frames++ ? seen->first : edge;
    seen->last = edge;
}

/* Let two seconds pass, then measure for a minute. */
static void run(SX7Media *m, Firmware *f)
{
    SX7Receiver *rx = &m->capture.rx;
    int64_t start = m->panel.last + 2 * SECOND, end = start + 60 * SECOND;
    f->proc = f->panel = (Frames){0};
    for (int64_t now = m->panel.last; now < end; now = sx7a_panel_deadline(m, now, end)) {
        sx7a_feed_post(m, now);
        if (sx7a_edge(rx, now)) {
            sx7a_capture_edge(m, rx->last);
        }
        unsigned edges = panel_frame(m, now);
        handle(f, edges);
        if (now >= start && edges & PROC_EDGE) {
            note(&f->proc, m->processor.last);
        }
        if (now >= start && edges & PANEL_EDGE) {
            note(&f->panel, m->panel.last);
        }
    }
}

/* Compare a mean rate in ten-thousandths of a hertz. The phase may move by a
 * few lines, which is less than one such step in a minute. */
static bool ran_at(const Frames *seen, int rate)
{
    int64_t span = seen->last - seen->first;
    return span > 59 * SECOND &&
           abs((int)(((seen->frames - 1) * 10000 * SECOND + span / 2) / span) - rate) <= 1;
}

static bool settled(const Firmware *f, int rate)
{
    return ran_at(&f->proc, rate) && ran_at(&f->panel, rate);
}

/* After a change of source, before the firmware has accepted a signal. */
static SX7Media fresh(uint32_t word)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    memset(scanout, 0, sizeof(scanout));
    active = 1;
    pll[0] = 98;
    pll[1] = 16;
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0x18380);
    sx7_put(cells, PROC_A + 4, 4, 1);
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0x900);
    set_total(PROC_A + 8, 2341, 2200);
    set_total(PANEL_TIMING, 1121, 2208);
    return (SX7Media){ .registers = cells, .video = video,
                       .capture.rx = { .stable = word, .next = 5000000 } };
}

static void check_hdmi(void)
{
    static const struct {
        uint32_t word;
        unsigned count, low, high;
        int rate;
        bool locked;
    } inputs[] = {
        {0x8110, 2343, 2230, 2487, 599401, true}, /* 1080p for comparison */
        /* One output frame for each field. */
        {0x8005, 2340, 2289, 2487, 600000, true}, /* 1080i */
        {0x8105, 2343, 2289, 2487, 599401, true},
        {0x8006, 2343, 2289, 2487, 599401, true}, /* 480i, 4:3 and 16:9 */
        {0x8106, 2340, 2289, 2487, 600000, true},
        {0x8007, 2343, 2289, 2487, 599401, true},
        {0x8015, 2809, 2748, 2985, 500000, true}, /* 576i */
        {0x8016, 2809, 2748, 2985, 500000, true},
        /* The firmware keeps the limits of 60 Hz for these computers. */
        {0x8091, 2004, 2230, 2487, 600233, false}, /* 70 Hz */
        {0x808a, 1945, 2230, 2487, 600233, false}, /* 72 Hz */
        {0x8086, 1872, 2230, 2487, 600233, false}, /* 75 Hz */
        {0x808b, 1872, 2230, 2487, 600233, false},
        {0x8092, 1872, 2230, 2487, 600233, false},
    };
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        SX7Media m = fresh(inputs[i].word);
        Firmware f = { .low = inputs[i].low, .high = inputs[i].high };
        run(&m, &f);
        assert(count_of(PROC_A) == inputs[i].count && settled(&f, inputs[i].rate));
        /* The input's own rate tells whether the display follows it. */
        uint64_t pixels = sx7a_period(SX7A_MODE(inputs[i].word));
        int input = sx7a_pixel_hz(inputs[i].word) * UINT64_C(10000) / pixels;
        assert(settled(&f, input) == inputs[i].locked);
    }
}

/* The decoder's raster describes a frame, and its fields come twice as fast.
 * Until the firmware accepts them the display runs at its own rate. */
static void check_decoded_fields(void)
{
    static const struct {
        unsigned columns, rows, family, count, low, high;
        int rate;
    } inputs[] = {
        {2200, 1125, 1, 2340, 2289, 2487, 600000}, /* 1080i at 74.25 MHz */
        {2640, 1125, 1, 2809, 2748, 2985, 500000},
        {858, 525, 0, 2343, 2289, 2487, 599401},   /* 480i at 13.5 MHz */
        {864, 625, 0, 2809, 2748, 2985, 500000},   /* 576i */
    };
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        SX7Media m = fresh(0x8020); /* a film stays locked on the cable */
        Firmware f = {0};
        sx7_put(cells, SX7A_CAP_ROUTE, 4, 0x12110012);
        raster(MPD_COLUMNS, inputs[i].columns);
        raster(MPD_ROWS, inputs[i].rows);
        raster(MPD_FAMILY, inputs[i].family);
        raster(MPD_SHIFT, 1);
        raster(MPD_INTERLACED, 1);
        raster(MPD_START, MPD_RUN);
        run(&m, &f);
        assert(count_of(PROC_A) == inputs[i].count && settled(&f, 599977));
        f.low = inputs[i].low;
        f.high = inputs[i].high;
        run(&m, &f);
        assert(count_of(PROC_A) == inputs[i].count && settled(&f, inputs[i].rate));
    }
}

/* HDMI 5 joins behind processor A, so its picture is never counted here. The
 * main receiver can hold any source meanwhile, or none. Both rasters run at
 * the rate measured on a TV, 59.9977 Hz. */
static void check_own_rate(void)
{
    static const struct {
        uint32_t word;
        unsigned count;
    } background[] = {{0, 0}, {0x8020, 5852}, {0x801f, 2809}, {0x8005, 2340}, {0x803f, 1170}};
    for (unsigned i = 0; i < sizeof(background) / sizeof(*background); ++i) {
        SX7Media m = fresh(background[i].word);
        Firmware f = {0};
        sx7_put(video, SX7A_FRC_SOURCE, 4, 6);
        run(&m, &f);
        assert(count_of(PROC_A) == background[i].count && settled(&f, 599977));
        assert(sx7_get(video, PANEL_RATES, 4) == 59998);
    }
}

/* A lost signal ends the counting. The frame in progress takes its full time
 * and the next ones keep the last total. */
static void check_signal_loss(void)
{
    SX7Media m = fresh(0x8105);
    Firmware f = { .low = 2289, .high = 2487 };
    run(&m, &f);
    assert(settled(&f, 599401));
    uint32_t total = sx7_get(cells, PROC_A + 8, 4);
    uint64_t pixels = ((total >> 16) + 1) * 2200ULL;
    int64_t due = m.processor.next;
    f.low = f.high = 0;
    m.capture.rx.stable = 0;
    assert(panel_frame(&m, due) & PROC_EDGE);
    assert(m.processor.last == due && !count_of(PROC_A));
    assert(m.processor.period == pixels * SX7A_PROCESSOR_UNITS);
    run(&m, &f);
    assert(sx7_get(cells, PROC_A + 8, 4) == total && !count_of(PROC_A));
    assert(settled(&f, SX7A_PROCESSOR_HZ * UINT64_C(10000) / pixels));
}

int main(void)
{
    check_hdmi();
    check_decoded_fields();
    check_own_rate();
    check_signal_loss();
    return 0;
}
