/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks the time arithmetic of hardware/lumo-clock.h.
 *
 * Covers the 400 MHz video timestamp, output rasters whose rate changes
 * while frames are due, the horizon with which the controller holds back the
 * other processors, and the common divisor that slows every clock. Long runs
 * must not drift or overflow, and an unknown divisor must end the process. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../hardware/lumo-clock.h"

static void check_late_retune(uint64_t before, uint64_t after, int64_t delay)
{
    uint64_t missed;
    SX7Scan live = {0};
    assert(sx7a_scan_edge(&live, 0, before, &missed) == 0);
    SX7Scan late = live;
    int64_t now = live.next + delay;
    unsigned frames = 0;
    while (live.next <= now) {
        int64_t due = live.next;
        assert(sx7a_scan_edge(&live, due, after, &missed) == due && !missed);
        ++frames;
    }
    /* A single late callback should reach the same edge and phase as
     * servicing every deadline, even if the new rate is much faster. */
    assert(sx7a_scan_edge(&late, now, after, &missed) == live.last);
    assert(missed == frames - 1 && late.next == live.next && late.fraction == live.fraction);
    assert(sx7a_scan_edge(&late, now, after, &missed) < 0);
}

static void check_raster(void)
{
    /* A frame at 60 Hz and one pixel of every clock are whole numbers. */
    const uint64_t second = SX7A_SCAN_UNITS * UINT64_C(1000000000);
    const uint64_t pixel = sx7a_pixel_units(2);
    assert(SX7A_SCAN_60 * 60 == second);
    assert(SX7A_PROCESSOR_UNITS * (uint64_t)SX7A_PROCESSOR_HZ == second);
    assert(pixel * 148500000 == second && sx7a_pixel_units(3) == pixel);
    assert(sx7a_pixel_units(1) * UINT64_C(297000000) == second);
    assert(sx7a_pixel_units(4) * UINT64_C(594000000) == second);

    const uint64_t film = 2200ULL * 5852 * SX7A_PROCESSOR_UNITS;
    check_late_retune(film, SX7A_SCAN_60, 40000000);
    check_late_retune(SX7A_SCAN_60, film, 40000000);
    check_late_retune(2208 * 1401 * pixel, SX7A_SCAN_60, 1087000000);
    SX7Scan scan = {0};
    uint64_t missed;
    __uint128_t at = 0;
    for (unsigned n = 0; n < 100000; n++) {
        int64_t due = (at + SX7A_SCAN_UNITS - 1) / SX7A_SCAN_UNITS;
        assert(due == scan.next);
        uint64_t step = n % 3 == 0 ? SX7A_SCAN_60 : n % 3 == 1
            ? 2208 * (1401 + (n % 2)) * pixel : 2200ULL * (2340 + (n % 2)) * SX7A_PROCESSOR_UNITS;
        if (due) {
            assert(sx7a_scan_edge(&scan, due - 1, step, &missed) < 0);
        }
        assert(sx7a_scan_edge(&scan, due + n % 200000, step, &missed) == due);
        assert(!missed);
        at += step;
    }
    scan = (SX7Scan){0};
    assert(sx7a_scan_edge(&scan, 200000, SX7A_SCAN_60, &missed) == 0 && !missed);
    assert(scan.next == 16666667 && scan.fraction == SX7A_SCAN_UNITS / 3);
    const uint64_t step = 2208 * 1345 * pixel;
    assert(sx7a_scan_edge(&scan, 50000000, SX7A_SCAN_60, &missed) == 50000000 && missed == 2);
    scan = (SX7Scan){.next = 50000000};
    assert(sx7a_scan_edge(&scan, 50000000, step, &missed) == 50000000 && !missed);
    assert(scan.next == 50000000 + (int64_t)((step + SX7A_SCAN_UNITS - 1) / SX7A_SCAN_UNITS));
    const int64_t pause = INT64_MAX - 50000000;
    uint64_t total = ((__uint128_t)(pause - 50000000) * SX7A_SCAN_UNITS - step) / SX7A_SCAN_60;
    int64_t latest = 50000000 + ((step + (__uint128_t)total * SX7A_SCAN_60 + SX7A_SCAN_UNITS - 1)
                                 / SX7A_SCAN_UNITS);
    assert(sx7a_scan_edge(&scan, pause, SX7A_SCAN_60, &missed) == latest);
    assert(missed == total);
    assert(sx7a_scan_edge(&scan, INT64_MAX, SX7A_SCAN_60, &missed) > latest);
    assert(scan.next == INT64_MAX);
    assert(sx7a_scan_edge(&scan, INT64_MAX, SX7A_SCAN_60, &missed) < 0);
    /* Full HD at 120 Hz, 4K at 60 Hz, the menu layer's own raster and
     * processor A's raster without an input. */
    assert(sx7a_scan_rate(2200ULL * 1125 * sx7a_pixel_units(1)) == 120000);
    assert(sx7a_scan_rate(4400ULL * 2250 * sx7a_pixel_units(0)) == 60000);
    assert(sx7a_scan_rate(2200ULL * 1126 * sx7a_pixel_units(2)) == 59947);
    assert(sx7a_scan_rate(2200ULL * 2341 * SX7A_PROCESSOR_UNITS) == 59998);
    assert(sx7a_scan_rate(SX7A_SCAN_60) == 60000 && !sx7a_scan_rate(0));
}

static void check_pace(unsigned divisor)
{
    SX7ClockPace master = {0}, mirror = {0};
    uint64_t epoch = UINT64_C(400000000000);
    uint64_t step = UINT64_C(100000) * divisor;
    uint64_t lead = SX7A_CLOCK_LEAD_NS * divisor;
    uint64_t gap = UINT64_C(2150000000);
    /* Ordinary interpolation, including a late poll within the budget. */
    assert(sx7a_pace_deadline(&master, epoch, epoch, divisor) == epoch);
    sx7a_forward_clock(&mirror, &master);
    assert(!mirror.lost && mirror.ceiling == epoch + lead);
    assert(sx7a_bounded_clock(epoch + step, mirror.ceiling, 0) == (int64_t)(epoch + step));
    uint64_t due = epoch + step;
    assert(sx7a_pace_deadline(&master, due + 4 * lead, due, divisor) == due);
    assert(!master.lost);
    sx7a_forward_clock(&mirror, &master);
    uint64_t before = mirror.ceiling;
    due += step;
    uint64_t now = due + gap;
    assert(sx7a_bounded_clock(now, before, 0) == (int64_t)before);
    /* A stalled controller resumes. Even a reader between the two
     * publications must see a time no earlier than the last deadline. */
    assert(sx7a_pace_deadline(&master, now, due, divisor) == now - lead);
    assert(master.lost == gap - lead);
    assert(sx7a_bounded_clock(now, before, master.lost) == (int64_t)before);
    sx7a_forward_clock(&mirror, &master);
    assert(sx7a_bounded_clock(now, mirror.ceiling, mirror.lost) == (int64_t)(due + lead));
    due += 2 * lead;
    assert(sx7a_pace_deadline(&master, now, due, divisor) == now + lead);
    /* A second stall is cumulative. A debugger pause shifts the
     * wall-time origin and the host sample equally, with no new loss. */
    uint64_t late = due + gap * 2;
    assert(sx7a_pace_deadline(&master, late, due, divisor) == late - lead);
    assert(sx7a_pace_deadline(&master, late + gap, due + gap, divisor) == late + gap - lead);
    assert(master.lost == 2 * gap - lead);
}

int main(void)
{
    check_pace(1);
    assert(sx7a_after_ns(37, SX7A_POLL_NS) == 200037);
    assert(sx7a_after_ns(INT64_MAX - 5, SX7A_POLL_NS) == INT64_MAX);
    assert(sx7a_earlier(37, 200037, 0) == 200037);
    assert(sx7a_earlier(37, 200037, 37) == 200037);
    assert(sx7a_earlier(37, 200037, 38) == 38);
    assert(sx7a_earlier(37, 200037, UINT64_MAX) == 200037);
    check_raster();
    const int64_t ns = 1000000000;
    assert(sx7a_video_stamp(0) == 0);
    assert(sx7a_video_stamp(ns) == 400000000u);
    const int64_t wrap = 10737418240;
    assert(sx7a_video_stamp(wrap - 1) == UINT32_MAX);
    assert(sx7a_video_stamp(wrap) == 0);
    assert(sx7a_video_stamp(wrap + 3) == 1);
    assert(sx7a_video_stamp(INT64_MAX) == (uint32_t)((__uint128_t)INT64_MAX * 400000000 / ns));
    for (int64_t day = 0; day <= 30; ++day) {
        int64_t begin = day * 86400 * ns;
        for (int64_t frame = 1; frame <= 60; ++frame) {
            int64_t edge = begin + (frame * ns + 59) / 60;
            uint32_t ticks = sx7a_video_stamp(edge) - sx7a_video_stamp(begin);
            assert(ticks == frame * 400000000 / 60);
        }
    }
    const char *name = "LUMO_SX7A_DIVISOR";
    assert(unsetenv(name) == 0 && sx7a_clock_divisor() == 1);
    assert(sx7a_host_wait_ns(200000, 1) == 200000);
    assert(sx7a_host_wait_ns(INT64_MAX, 1) == INT64_MAX);
    const char *options[] = {"2", "4", "6", "8", "16"};
    for (unsigned i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
        assert(setenv(name, options[i], 1) == 0);
        unsigned divisor = sx7a_clock_divisor();
        check_pace(divisor);
        assert(divisor == (unsigned)atoi(options[i]));
        assert(sx7a_host_wait_ns(-1, divisor) == -1);
        assert(!sx7a_host_wait_ns(0, divisor));
        assert(sx7a_host_wait_ns(200000, divisor) == 200000 * divisor);
        int64_t limit = INT64_MAX / divisor;
        assert(sx7a_host_wait_ns(limit, divisor) == limit * divisor);
        assert(sx7a_host_wait_ns(limit + 1, divisor) == INT64_MAX);
        assert(sx7a_host_wait_ns(INT64_MAX, divisor) == INT64_MAX);
        assert(sx7a_controller_ns(0, divisor) == 0);
        assert(sx7a_controller_ns(144000, divisor) == 1000000 * divisor);
        /* Multiplication overflows 64 bits even within an ordinary run. */
        assert(sx7a_controller_ns(144000000ULL * 900, divisor) == 900000000000ULL * divisor);
    }
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        assert(setenv(name, "4x", 1) == 0);
        sx7a_clock_divisor();
        _exit(0);
    }
    int result;
    assert(waitpid(child, &result, 0) == child && WIFEXITED(result) && WEXITSTATUS(result) == 1);
    return 0;
}
