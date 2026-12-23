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
 * stamp and the frame edges of a raster with any period (SX7Scan). Edges
 * are rounded from the exact period each time, so a long run does not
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

/* uCsim ticks per second of the C52, twelve for each count of its timers.
 * The stock program derives its 1 ms tick and its serial rate from a 24 MHz
 * crystal, half of which reaches the timers. A TV confirms it: a CEC poll
 * round of 2,000 ticks took 2.0019 s there. How long one instruction takes
 * on the real controller is not known. */
#define SX7A_C52_HZ 144000000u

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

/* Rasters are timed in units of 1/30591 ns. 30591 is 99 times 309, so a
 * pixel at 309 MHz, one at 148.5 MHz and a full 60 Hz frame are all whole
 * numbers. The deadline rounds up to the first ns of the edge. Carry that
 * rounding error across timing writes. */
#define SX7A_SCAN_UNITS 30591u
#define SX7A_SCAN_60 UINT64_C(509850000000)

/* Processor A's pixel clock, and one of its pixels in the unit above. The
 * stock display firmware derives its line limits from 309 MHz. The raster it
 * uses without an input, 2200 x 2341, then lasts as long as the frames
 * measured on a TV (docs/STARTUP.md, "Display processor and panel clocks"). */
#define SX7A_PROCESSOR_HZ 309000000u
#define SX7A_PROCESSOR_UNITS 99000u

/* Selectors 0 to 3 of the video PLL give 594, 297, 148.5 and 148.5 MHz.
 * The duration of one pixel, in the unit above. */
static inline unsigned sx7a_pixel_units(unsigned selector)
{
    static const uint32_t units[] = {51500, 103000, 206000, 206000};
    return units[selector & 3];
}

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

/* Rate of a raster in thousandths of a hertz, for the board monitor. */
static inline uint32_t sx7a_scan_rate(uint64_t period)
{
    return period ? (SX7A_SCAN_UNITS * UINT64_C(1000000000000) + period / 2) / period : 0;
}

#endif
