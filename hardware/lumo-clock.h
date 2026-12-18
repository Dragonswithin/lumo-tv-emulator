/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional common time scale for the SX7A application processors and C52.
 * The sandbox supplies the same divisor to all four processes. */
#ifndef LUMO_CLOCK_H
#define LUMO_CLOCK_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline unsigned sx7a_clock_divisor(void)
{
    const char *value = getenv("LUMO_SX7A_DIVISOR");
    if (!value) {
        return 1;
    }
    if (!strcmp(value, "2") || !strcmp(value, "4") ||
        !strcmp(value, "6") || !strcmp(value, "8")) {
        return value[0] - '0';
    }
    if (!strcmp(value, "16")) {
        return 16;
    }
    exit(1);
}

/* Estimated uCsim C52 ticks per second from the stock controller's own
 * 40-second timer. This is a simulator calibration, not a crystal marking. */
#define SX7A_C52_HZ 138240000u

static inline uint64_t sx7a_controller_ns(uint64_t ticks, unsigned divisor)
{
    return (uint64_t)((__uint128_t)ticks * 1000000000u * divisor / SX7A_C52_HZ);
}

/* Provisional 60 Hz display output. Three frames are exactly 50 ms.
 * Round each edge up to the first nanosecond at or after it. Bound the
 * arithmetic within a triplet so a late host tick cannot shift the
 * phase or schedule a burst of interrupts at the end of a long pause. */
static inline int64_t sx7a_frame_edge(int64_t now, unsigned next)
{
    const int64_t group = 50000000;
    int64_t offset = now % group;
    int64_t index = offset * 3 / group + next;
    int64_t start = now - offset;
    int64_t delta = (index * group + 2) / 3;
    return start > INT64_MAX - delta ? INT64_MAX : start + delta;
}

static inline int64_t sx7_next_frame(int64_t now)
{
    return sx7a_frame_edge(now, 1);
}

/* Count elapsed output periods without replaying them. The most recent
 * edge is serviced now. A zero deadline belongs to the first poll. */
static inline uint64_t sx7a_frame_index(int64_t now)
{
    return (uint64_t)(now / 50000000) * 3 + now % 50000000 * 3 / 50000000;
}

static inline uint64_t sx7a_frames_skipped(int64_t due, int64_t now)
{
    return due > 0 && now > due ? sx7a_frame_index(now) - sx7a_frame_index(due) : 0;
}

#endif
