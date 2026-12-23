/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The time base of the M60-D1's processors, four processes on the host.
 *
 * The controller (C52) sets the pace. It publishes how far guest time may
 * run (SX7ClockPace), and sx7a-clock.patch keeps the virtual clock of the
 * three QEMU processes behind that. If the host falls behind, all deadlines
 * move together and no controller cycle is skipped. An optional divisor
 * slows everything by the same factor. The sandbox gives it to all four.
 *
 * The rest is arithmetic for the device models: the 400 MHz video time
 * stamp, the 60 Hz frame edges and rasters with another period (SX7Scan).
 * Edges are rounded from the exact period each time, so a long run does not
 * drift. The callers own all state. */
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

/* QEMU uses -1 for an empty timer list. Compare virtual timer
 * delays with real-time events only after converting to host ns.
 * Timer expiration and all guest-visible periods stay virtual. */
static inline int64_t sx7a_host_wait_ns(int64_t delay, unsigned divisor)
{
    if (delay <= 0 || divisor == 1) {
        return delay;
    }
    return delay > INT64_MAX / divisor ? INT64_MAX : delay * divisor;
}

/* Estimated uCsim C52 ticks per second from the stock controller's own
 * 40-second timer. This is a simulator calibration, not a crystal marking. */
#define SX7A_C52_HZ 138240000u

static inline uint64_t sx7a_controller_ns(uint64_t ticks, unsigned divisor)
{
    return (uint64_t)((__uint128_t)ticks * 1000000000u * divisor / SX7A_C52_HZ);
}

/* The CPUs also poll shared RAM for asynchronous writes. A known
 * device deadline can bring a poll forward, never push it back. */
#define SX7A_POLL_NS INT64_C(200000)

static inline int64_t sx7a_after_ns(int64_t now, int64_t delay)
{
    return now > INT64_MAX - delay ? INT64_MAX : now + delay;
}

static inline int64_t sx7a_earlier(int64_t now, int64_t wake, uint64_t edge)
{
    return edge > (uint64_t)now && edge < (uint64_t)wake ? (int64_t)edge : wake;
}

/* Host CLOCK_MONOTONIC nanoseconds. The C52 publishes a horizon for
 * the ARM VM. ARM mirrors it for both media VMs on the host video page.
 * A zero horizon keeps the ordinary independent QEMU clock. */
#define SX7A_REFERENCE 0x6f00u
#define SX7A_CLOCK_LEAD_NS UINT64_C(2000000)
typedef struct {
    uint64_t ceiling, lost;
} SX7ClockPace;

/* Called under the device lock. Implemented in sx7a-clock.patch. */
void sx7a_reference_clock(const SX7ClockPace *clock);

static inline void sx7a_publish_clock(SX7ClockPace *out, uint64_t ceiling, uint64_t lost)
{
    __atomic_store_n(&out->lost, lost, __ATOMIC_RELEASE);
    __atomic_store_n(&out->ceiling, ceiling, __ATOMIC_RELEASE);
}

static inline void sx7a_forward_clock(SX7ClockPace *out, const SX7ClockPace *in)
{
    uint64_t ceiling = __atomic_load_n(&in->ceiling, __ATOMIC_ACQUIRE);
    uint64_t lost = __atomic_load_n(&in->lost, __ATOMIC_ACQUIRE);
    sx7a_publish_clock(out, ceiling, lost);
}

/* Interpolate normally between batches, at most 2 guest ms ahead.
 * Absorb short scheduling delays using the existing absolute deadline.
 * Beyond 8 ms move all deadlines together, leaving 2 ms to recover.
 * Never skip a C52 cycle or change the guest's timer programming.
 *
 * Publish the new loss before lifting the ceiling. A reader observing
 * the previous ceiling with the new loss still sees monotonic time:
 * at publication, now - lost is at least the previous ceiling. */
static inline uint64_t sx7a_pace_deadline(SX7ClockPace *clock, uint64_t now,
                                          uint64_t due, unsigned divisor)
{
    uint64_t lead = SX7A_CLOCK_LEAD_NS * divisor;
    uint64_t lost = __atomic_load_n(&clock->lost, __ATOMIC_RELAXED);
    if (now > due + lost + 4 * lead) {
        lost = now - due - lead;
    }
    sx7a_publish_clock(clock, due + lead, lost);
    return due + lost;
}

static inline int64_t sx7a_bounded_clock(uint64_t now, uint64_t ceiling, uint64_t lost)
{
    return now - lost < ceiling ? now - lost : ceiling;
}

/* Profile 488 display firmware divides 400,000,000 by the difference
 * between adjacent video timestamps. Both capture and panel stamps
 * wrap at 32 bits. Times are nonnegative virtual nanoseconds. */
static inline uint32_t sx7a_video_stamp(int64_t ns)
{
    return (uint32_t)((uint64_t)ns * 2 / 5);
}

/* A 297th of a nanosecond represents a 300 MHz pixel, a 148.5 MHz
 * pixel and a full 60 Hz frame exactly. The deadline rounds up to the
 * first ns of the edge. Carry that rounding error across timing writes. */
#define SX7A_SCAN_UNITS 297u
#define SX7A_SCAN_60 UINT64_C(4950000000)

typedef struct {
    int64_t last, next;
    uint64_t period;
    unsigned fraction;
} SX7Scan;

static inline int64_t sx7a_scan_edge(SX7Scan *scan, int64_t now, uint64_t period,
                                     uint64_t *skipped)
{
    if (now < scan->next || scan->next == INT64_MAX) {
        return -1;
    }
    /* The previous setting fixed the pending deadline. Latch the new
     * period at that edge, including when a late callback spans further
     * frames. Never leave another edge due at the same virtual time. */
    __uint128_t late = (__uint128_t)(now - scan->next) * SX7A_SCAN_UNITS + scan->fraction;
    *skipped = scan->period ? late / period : 0;
    uint64_t remainder = late % period;
    int64_t edge = now - remainder / SX7A_SCAN_UNITS;
    uint64_t extra = remainder % SX7A_SCAN_UNITS;
    int64_t delay = (period - extra + SX7A_SCAN_UNITS - 1) / SX7A_SCAN_UNITS;
    scan->fraction = extra + delay * SX7A_SCAN_UNITS - period;
    scan->last = edge;
    scan->period = period;
    scan->next = edge > INT64_MAX - delay ? INT64_MAX : edge + delay;
    return edge;
}

/* Provisional 60 Hz ARM mixer output. Three frames are exactly 50 ms.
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
