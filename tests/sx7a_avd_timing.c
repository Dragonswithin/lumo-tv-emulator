/* SPDX-License-Identifier: GPL-2.0-or-later */
/* No FFmpeg, guest or wall clock. All times are virtual nanoseconds. */
#include "../hardware/avd-timing.h"
#include <assert.h>

/* Round rates for the arithmetic. measured() looks at the real ones. */
static struct avd_timing engine(void)
{
    return (struct avd_timing){.blocks_s = 1000000, .bus_mb_s = 1200};
}

/* What an M60-D1 reached with its clock at 4 to 8 times the normal speed. */
static void measured(void)
{
    struct avd_timing t = {.blocks_s = AVD_BLOCKS_S, .bus_mb_s = AVD_BUS_MB_S};
    struct avd_work w = {.width = 1920, .height = 1080, .directions = 2, .input = 15000, .payload = 15000};
    t.scan_bytes_s = avd_scan_rate(1920, 1080, 16666667, false);
    assert(avd_submit(&t, 0, 0, 0, w));
    assert(t.jobs->due > 1000000000 / 105 && t.jobs->due < 1000000000 / 86);
    static const struct { unsigned width, height, rate, low, high; } chip[] = {
        {1920, 1080, AVD_PACE_HEVC_BLOCKS_S, 415, 433},
        {3840, 2160, AVD_PACE_HEVC_BLOCKS_S, 115, 120},
        {3840, 2160, AVD_PACE_HEVC10_BLOCKS_S, 92, 97},
        {3840, 2160, AVD_PACE_VP9_BLOCKS_S, 34, 36},
    };
    for (unsigned i = 0; i < sizeof(chip) / sizeof(*chip); i++) {
        struct avd_pace p = {0};
        uint64_t now = 5000000000;
        unsigned shown = 0;
        for (uint64_t at = now; at < now + 1000000000; at += 100000) {
            if (avd_pace_done(&p, at, chip[i].width, chip[i].height, chip[i].rate)) {
                avd_pace_next(&p, at, false);
                shown++;
            }
        }
        assert(shown >= chip[i].low && shown <= chip[i].high);
    }
    struct avd_pace p = {0};
    assert(!avd_pace_done(&p, 1000, 16, 16, AVD_PACE_HEVC_BLOCKS_S) && p.due == 1000 + 300000 + 252);
    assert(avd_pace_done(&p, p.due + 5, 16, 16, AVD_PACE_HEVC_BLOCKS_S));
    avd_pace_next(&p, 9000000, true);                    /* it waited for a store */
    assert(!avd_pace_done(&p, 9000100, 16, 16, AVD_PACE_HEVC_BLOCKS_S) && p.due == 9000000 + 300252);
    avd_pace_next(&p, p.due, false);
    avd_pace_idle(&p);
    assert(!avd_pace_done(&p, 20000000, 16, 16, AVD_PACE_HEVC_BLOCKS_S) && p.due == 20300252);
}

static void pictures(void)
{
    struct avd_timing t = engine();
    struct avd_work w = {.width = 1920, .height = 1080, .input = 10014, .payload = 10000};
    uint64_t last = 0;
    for (unsigned references = 0; references <= 2; references++) {
        w.directions = references;
        assert(avd_submit(&t, 100, 0, 1, w));
        const struct avd_job *j = t.jobs;
        assert(j->input == 10014 && j->output == 1920 * 1088 * 3 / 2);
        assert(j->references == j->output * references);
        assert(j->core_ns == 50000 + 8160 * 1000 + 80000);
        assert(j->bus_ns == (5 * (10014 + j->output * (1 + references)) + 5) / 6);
        assert(!j->scan_ns && j->due > last && j->due == 100 + j->core_ns + j->bus_ns);
        last = j->due;
        assert(!avd_retire(&t, last - 1) && avd_retire(&t, last) && !avd_retire(&t, last));
    }
    assert(t.totals.completed == 3 && !t.totals.wait_ns && !t.totals.late_ns);
    assert(t.totals.input == 30042 && t.totals.references == t.totals.output);
    assert(t.totals.peak_ns == last - 100);
    w.input = w.payload = 500;
    w.lost = true;
    assert(avd_submit(&t, last, 0, 2, w));
    assert(t.jobs->core_ns == 54000 && t.jobs->bus_ns == 417);
    assert(!t.jobs->output && !t.jobs->references);
    assert(avd_retire(&t, t.jobs->due));
    assert(t.totals.rejected == 1 && !t.totals.rated);
}

static void playback(void)
{
    struct avd_work w = {.width = 1920, .height = 1080, .directions = 2, .rate_x100 = 3000,
                         .input = 10000, .payload = 10000};
    struct avd_timing t = engine();
    t.scan_bytes_s = avd_scan_rate(1920, 1080, 33333333, false);
    assert(avd_submit(&t, 0, 0, 0, w));
    struct avd_job first = *t.jobs;
    assert(first.period == 33333334 && first.due < first.period);
    assert(avd_retire(&t, first.due + first.period));
    assert(t.totals.rated == 1 && !t.totals.over_period); /* a slow host */
    t.bus_mb_s = 300;
    assert(avd_submit(&t, 2 * first.period, 0, 0, w));
    assert(t.jobs->bus_ns > first.bus_ns * 4 && t.jobs->core_ns == first.core_ns);
    assert(t.jobs->due > 3 * first.period && avd_retire(&t, t.jobs->due));
    assert(t.totals.rated == 2 && t.totals.over_period == 1); /* a slow bus */
}

static void contention(void)
{
    struct avd_timing t = engine();
    uint64_t rate = avd_scan_rate(1920, 1080, 40000000, false);
    assert(rate == 77760000 && rate == avd_scan_rate(1920, 1080, 20000000, true));
    assert(!avd_scan_rate(1920, 1080, 0, true));
    struct avd_work w = {.width = 1280, .height = 720, .directions = 1, .input = 1200, .payload = 1200};
    assert(avd_submit(&t, 0, 0, 7, w));
    struct avd_job first = *t.jobs;
    assert(!avd_submit(&t, 0, 0, 7, w) && !avd_submit(&t, 0, AVD_STREAMS, 7, w));
    assert(avd_submit(&t, 1, 1, 2, w));
    assert(avd_submit(&t, 2, 2, 0, w));
    assert(!avd_submit(&t, 2, 1, 1, w));
    assert(t.count == 3 && first.core_ns == 3659600 && first.bus_ns == 2305000);
    t.scan_bytes_s = rate;
    assert(avd_withdraw(&t, 1, 3) == 2 && t.count == 2 && t.jobs->due == first.due);
    assert(avd_retire(&t, first.due + 5000));
    assert(t.jobs->stream == 2 && t.jobs->start == first.due);
    assert(t.jobs->bus_ns > first.bus_ns && t.jobs->core_ns == first.core_ns);
    uint64_t penalty = t.jobs->bus_ns - first.bus_ns;
    assert(avd_retire(&t, t.jobs->due));
    assert(t.totals.wait_ns == first.due - 2 && t.totals.late_ns == 5000);
    assert(t.totals.scan_ns == penalty && t.totals.bus_ns == 2 * first.bus_ns + penalty);
    assert(t.totals.completed == 2 && t.totals.cancelled == 1);
}

static void graphics(void)
{
    struct avd_timing t = engine();
    const uint64_t step = 40000000;
    struct avd_work w = {.width = 1280, .height = 720, .directions = 1, .input = 35200};
    assert(!avd_graphics_sample(&t, step, 32u << 20) && !t.graphics.bytes_s);
    t.shared_mb_s = 1600;
    t.scan_bytes_s = 200000000;
    /* 400 MB/s fits outside the 1,200 MB/s video budget. */
    assert(avd_graphics_sample(&t, step, 16000000) && t.graphics.bytes_s == 400000000);
    assert(avd_submit(&t, step, 0, 1, w) && !t.jobs->graphics_ns);
    assert(t.jobs->bus_ns == 2800000);
    uint64_t scan = t.jobs->scan_ns;
    assert(avd_retire(&t, t.jobs->due));
    assert(!avd_graphics_sample(&t, step + 10, 52000000));
    /* At 900 MB/s only 500 MB/s is left for decoding. */
    assert(avd_graphics_sample(&t, 2 * step, 52000000) && t.graphics.bytes_s == 900000000);
    assert(avd_submit(&t, 2 * step, 0, 2, w));
    uint64_t due = t.jobs->due;
    assert(t.jobs->bus_ns == 5600000 && t.jobs->graphics_ns == 2800000 && t.jobs->scan_ns == scan);
    assert(avd_submit(&t, 2 * step, 1, 3, w));
    /* The active deadline stays put. Pending work sees the next sample.
     * Even a huge burst must leave a quarter for the decoder. */
    assert(avd_graphics_sample(&t, 3 * step, UINT64_MAX) && t.graphics.bytes_s == 1600000000);
    assert(t.jobs->due == due && avd_retire(&t, 3 * step));
    assert(t.totals.graphics_ns == 2800000 && t.jobs->bus_ns == 9333334);
    assert(avd_withdraw(&t, 1, 3 * step) == 3 && t.totals.graphics_ns == 2800000);
    assert(avd_graphics_sample(&t, 4 * step, 0) && t.graphics.bytes_s == 0);
    assert(avd_graphics_sample(&t, 5 * step, 16000000));
    assert(avd_graphics_sample(&t, 9 * step, 32000000) && !t.graphics.bytes_s);
    /* A lower shared ceiling also limits video on an otherwise idle bus. */
    t.shared_mb_s = 600;
    assert(avd_submit(&t, 9 * step, 0, 0, w));
    assert(t.jobs->bus_ns == 7000000 && !t.jobs->graphics_ns);
}

static void cancellation(void)
{
    struct avd_timing t = engine();
    struct avd_work w = {.width = 1920, .height = 1080, .directions = 1, .input = 100, .payload = 100};
    assert(avd_submit(&t, 0, 2, 1, w));
    w = (struct avd_work){.width = 320, .height = 176, .input = 100, .payload = 100};
    assert(avd_submit(&t, 1, 0, 9, w));
    uint64_t abandoned = t.jobs->due;
    assert(avd_withdraw(&t, 2, 7000) == 1);
    assert(t.count == 1 && t.jobs->stream == 0 && t.jobs->start == 7000 && t.jobs->due < abandoned);
    assert(avd_withdraw(&t, 2, 8000) == UINT32_MAX);
    assert(avd_retire(&t, t.jobs->due) && !avd_retire(&t, abandoned));
    assert(t.totals.input == 100 && !t.totals.references && t.totals.wait_ns == 6999);
    assert(t.totals.completed == 1 && t.totals.cancelled == 1);
}

static void limits(void)
{
    struct avd_timing t = {.blocks_s = 50000, .bus_mb_s = 32};
    t.scan_bytes_s = avd_scan_rate(4096, 2160, 1, false);
    struct avd_work w = {.width = 8192, .height = 4096, .directions = 2,
                         .input = 64u << 20, .payload = 64u << 20};
    assert(avd_submit(&t, 0, 0, 1, w));
    /* Leave a quarter of the port. Even this job must finish. */
    assert(t.jobs->bus_ns == 208u * 1024ull * 1024 * 125);
    assert(avd_retire(&t, t.jobs->due));
    assert(avd_submit(&t, INT64_MAX - 1, 0, 1, w));
    assert(t.jobs->due == INT64_MAX && !avd_retire(&t, INT64_MAX - 1));
}

int main(void)
{
    pictures();
    playback();
    contention();
    graphics();
    cancellation();
    measured();
    limits();
    return 0;
}
