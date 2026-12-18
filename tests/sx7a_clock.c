/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../hardware/lumo-clock.h"

int main(void)
{
    const int64_t ns = 1000000000;
    assert(sx7a_frame_edge(0, 0) == 0);
    assert(sx7_next_frame(0) == 16666667);
    assert(sx7_next_frame(16666667) == 33333334);
    assert(sx7_next_frame(33333334) == 50000000);
    for (int64_t day = 0; day <= 30; ++day) {
        int64_t begin = day * 86400 * ns;
        for (int64_t frame = 1; frame <= 60; ++frame) {
            int64_t edge = begin + (frame * ns + 59) / 60;
            /* A 200 µs late clock poll and skipped ticks do not drift. */
            assert(sx7_next_frame(edge - 1) == edge);
            assert(sx7a_frame_edge(edge, 0) == edge);
            assert(sx7a_frame_edge(edge + 200000, 0) == edge);
            assert(sx7_next_frame(edge) == sx7_next_frame(edge + 200000));
            assert(sx7a_frames_skipped(edge, edge + 200000) == 0);
            assert(sx7a_frames_skipped(edge, sx7_next_frame(edge) - 1) == 0);
            assert(sx7a_frames_skipped(edge, sx7_next_frame(edge)) == 1);
            assert(sx7a_frames_skipped(edge, edge + ns) == 60);
        }
    }
    assert(sx7_next_frame(INT64_MAX - 1) == INT64_MAX);
    assert(!sx7a_frames_skipped(0, ns));
    assert(!sx7a_frames_skipped(ns, ns - 1));
    assert(sx7a_frames_skipped(ns, INT64_MAX) == (uint64_t)((__int128_t)INT64_MAX * 60 / ns) - 60);
    const char *name = "LUMO_SX7A_DIVISOR";
    assert(unsetenv(name) == 0 && sx7a_clock_divisor() == 1);
    const char *options[] = {"2", "4", "6", "8", "16"};
    for (unsigned i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
        assert(setenv(name, options[i], 1) == 0);
        unsigned divisor = sx7a_clock_divisor();
        assert(divisor == (unsigned)atoi(options[i]));
        assert(sx7a_controller_ns(0, divisor) == 0);
        assert(sx7a_controller_ns(138240, divisor) == 1000000 * divisor);
        /* Multiplication overflows 64 bits even within an ordinary run. */
        assert(sx7a_controller_ns(138240000ULL * 900, divisor) == 900000000000ULL * divisor);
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
