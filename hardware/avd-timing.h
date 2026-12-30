/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The time that decoding takes on the SX7A, for the stream decoder with
 * H.264 and for the HEVC and VP9 decoders (struct avd_pace, at the end).
 *
 * One stream decoder serves three streams, in the order pictures acquire
 * stores. It shares a finite memory budget
 * with the main video scan and optionally graphics. Times are AV virtual
 * ns. The caller produces pixels independently and retires a picture
 * only after its deadline.
 *
 * Measured on an M60-D1 in December 2026, with the player's clock at 4 to 8
 * times its normal speed: H.264 1080p with B pictures began at 90 pictures/s
 * and averaged 105, where the firmware may have left some out. HEVC reached
 * 424 pictures/s at 1080p and 117 at 2160p. Under the rules below that HEVC
 * stream moves 4,400 MB/s, so the bus carries at least AVD_BUS_MB_S. With
 * it, 1,000,000 blocks/s give 93 H.264 pictures/s at 1080p.
 *
 * VP8 in 1080p came out with 55.5 pictures/s of a movie that needed 63 on
 * December 28, hidden ones included, while the display showed it. That is
 * twice the core's time for H.264. In 720p a picture took at least 9.6 ms,
 * which is more than these rules give.
 *
 * How the time divides between core and bus is an estimate. Count whole
 * 16 x 16 blocks, including cropped rows. One 8-bit 4:2:0 block writes 384
 * bytes. Use a frame-equivalent read for
 * each prediction direction, regardless of the number of available
 * references. There is no reason to touch guest RAM for those reads.
 * The video rate limits the decoder and scan. A separate shared rate
 * can also account for GPU writes and the 2D engine's traffic. */
#ifndef AVD_TIMING_H
#define AVD_TIMING_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define AVD_STREAMS 3u
#ifndef AVD_BLOCKS_S
#define AVD_BLOCKS_S 1000000u
#endif
#ifndef AVD_BUS_MB_S
#define AVD_BUS_MB_S 4000u
#endif
#ifndef AVD_SHARED_MB_S
#define AVD_SHARED_MB_S 0u        /* no separate limit on video plus graphics */
#endif
#define AVD_SETUP_NS 50000u
#define AVD_BYTE_NS 8u

struct avd_work {
    unsigned width, height, directions, rate_x100;
    uint64_t input, payload; /* ring bytes, then bytes without PES headers */
    bool lost;
    bool slow; /* VP8 */
};

struct avd_job {
    unsigned stream, store;
    uint64_t queued, start, due, period;
    uint64_t input, references, output;
    uint64_t core_ns, bus_ns, scan_ns, graphics_ns;
};

/* Charge bytes and time only on completion. Keep the order of these
 * 64-bit counters in step with sim/board_counters.py. */
struct avd_totals {
    uint64_t requests, completed, ready, ends, cancelled, skipped, filtered, rejected;
    uint64_t rated, over_period;
    uint64_t input, references, output, remaining;
    uint64_t core_ns, bus_ns, scan_ns, wait_ns, last_ns, peak_ns, late_ns;
    uint64_t graphics_ns;
};

struct avd_graphics {
    uint64_t since, bytes, bytes_s;
};

struct avd_timing {
    uint32_t blocks_s, bus_mb_s, shared_mb_s;
    uint64_t scan_bytes_s;
    struct avd_graphics graphics;
    struct avd_job jobs[AVD_STREAMS];
    unsigned count;
    struct avd_totals totals;
};

/* Round up only once per resource. The input ring is at most 64 MiB
 * and avd_layout limits the planes to 8192 x 4096. */
static inline uint64_t avd_duration(uint64_t units, uint64_t per_second)
{
    return (units * 1000000000 + per_second - 1) / per_second;
}

/* One frame per progressive period or two field periods. Take visible
 * samples even when the firmware repeats the same address. */
static inline uint64_t avd_scan_rate(unsigned width, unsigned height, uint32_t period, bool field)
{
    uint64_t bytes = (uint64_t)width * height * 3 / 2;
    return period ? avd_duration(bytes, (uint64_t)period * (field ? 2 : 1)) : 0;
}

/* Sample completed graphics transfers in AV virtual time. Average over at
 * least two 60 Hz frames so one large write does not become a rate over
 * a few microseconds. Drop stale history after 100 ms without a sample.
 * Clamp before multiplying by 1e9, including after a counter reset. */
static inline bool avd_graphics_sample(struct avd_timing *t, uint64_t now, uint64_t bytes)
{
    struct avd_graphics *g = &t->graphics;
    uint64_t elapsed = now - g->since;
    if (!t->shared_mb_s || elapsed < 33333333u) {
        return false;
    }
    uint64_t rate = 0;
    if (elapsed <= 100000000u && bytes >= g->bytes) {
        uint64_t delta = bytes - g->bytes, limit = (uint64_t)t->shared_mb_s * 1000000;
        rate = delta > limit * elapsed / 1000000000 ? limit : avd_duration(delta, elapsed);
    }
    bool changed = rate != g->bytes_s;
    *g = (struct avd_graphics){.since = now, .bytes = bytes, .bytes_s = rate};
    return changed;
}

/* Sample contention at the start of each picture. Keep a quarter of the
 * budget for decoding even for a nonsensical raster or a stress test.
 * The effective compute and transfer costs are additive. */
static inline void avd_begin(struct avd_timing *t, uint64_t now)
{
    struct avd_job *j = t->jobs;
    uint64_t budget = (uint64_t)t->bus_mb_s * 1000000;
    uint64_t shared = (uint64_t)t->shared_mb_s * 1000000;
    if (shared && shared < budget) {
        budget = shared;
    }
    uint64_t scan = t->scan_bytes_s < budget * 3 / 4 ? t->scan_bytes_s : budget * 3 / 4;
    uint64_t traffic = j->input + j->references + j->output;
    j->bus_ns = avd_duration(traffic, budget - scan);
    j->scan_ns = j->bus_ns - avd_duration(traffic, budget);
    /* Graphics first uses any headroom outside the video allocation.
     * Only a tighter combined limit adds a delay to decoding. */
    if (shared && t->graphics.bytes_s > shared - budget) {
        uint64_t excess = t->graphics.bytes_s - (shared - budget);
        uint64_t room = budget * 3 / 4 - scan;
        uint64_t total = avd_duration(traffic, budget - scan - (excess < room ? excess : room));
        j->graphics_ns = total - j->bus_ns;
        j->bus_ns = total;
    }
    j->start = now > j->queued ? now : j->queued;
    uint64_t delay = j->core_ns + j->bus_ns;
    j->due = delay > INT64_MAX - j->start ? INT64_MAX : j->start + delay;
}

/* At most one held request per stream. A refused picture still used
 * input bandwidth and parser time, but produced no frame. */
static inline bool avd_submit(struct avd_timing *t, uint64_t now, unsigned stream, unsigned store,
                              struct avd_work w)
{
    if (t->count >= AVD_STREAMS || stream >= AVD_STREAMS) {
        return false;
    }
    for (unsigned i = 0; i < t->count; i++) {
        if (t->jobs[i].stream == stream) {
            return false;
        }
    }
    uint64_t blocks = w.lost ? 0 : ((w.width + 15) / 16) * ((w.height + 15) / 16);
    t->jobs[t->count++] = (struct avd_job){
        .stream = stream, .store = store, .queued = now,
        .period = w.rate_x100 ? avd_duration(100, w.rate_x100) : 0,
        .input = w.input, .references = blocks * 384 * w.directions, .output = blocks * 384,
        .core_ns = AVD_SETUP_NS + avd_duration(w.slow ? 2 * blocks : blocks, t->blocks_s) + AVD_BYTE_NS * w.payload,
    };
    if (t->count == 1) {
        avd_begin(t, now);
    }
    return true;
}

static inline void avd_remove(struct avd_timing *t, unsigned index, uint64_t next)
{
    t->count--;
    memmove(t->jobs + index, t->jobs + index + 1, (t->count - index) * sizeof(*t->jobs));
    if (!index && t->count) {
        avd_begin(t, next);
    }
}

/* Cancelling a waiting stream leaves the current deadline alone.
 * Cancelling a running stream frees the engine at once. */
static inline unsigned avd_withdraw(struct avd_timing *t, unsigned stream, uint64_t now)
{
    for (unsigned i = 0; i < t->count; i++) {
        if (t->jobs[i].stream == stream) {
            unsigned store = t->jobs[i].store;
            t->totals.cancelled++;
            avd_remove(t, i, now);
            return store;
        }
    }
    return UINT32_MAX;
}

/* A late worker can catch up without billing the next picture for the
 * host scheduling delay. Report the worst such delay separately. */
static inline bool avd_retire(struct avd_timing *t, uint64_t now)
{
    const struct avd_job *j = t->jobs;
    if (!t->count || now < j->due) {
        return false;
    }
    struct avd_totals *c = &t->totals;
    c->completed++;
    c->rejected += !j->output;
    if (j->period) {
        /* Compare modeled queue + service with one nominal source
         * interval. A buffered player can absorb occasional excess. */
        c->rated++;
        c->over_period += j->due - j->queued > j->period;
    }
    c->input += j->input;
    c->references += j->references;
    c->output += j->output;
    c->core_ns += j->core_ns;
    c->bus_ns += j->bus_ns;
    c->scan_ns += j->scan_ns;
    c->graphics_ns += j->graphics_ns;
    c->wait_ns += j->start - j->queued;
    c->last_ns = j->due - j->start;
    if (c->last_ns > c->peak_ns) {
        c->peak_ns = c->last_ns;
    }
    if (now - j->due > c->late_ns) {
        c->late_ns = now - j->due;
    }
    avd_remove(t, 0, j->due);
    return true;
}

/* A fixed time for each picture and one for each coded 16 x 16 block, memory
 * included. HEVC has it from the two measured rates. With ten bits it reached
 * 94.7 pictures/s at 2160p, a quarter less, as for a quarter more bytes. VP9
 * has the fixed time of HEVC and its own rate, from two clips in 2160p: 36.0
 * and 34.5 pictures/s with 41 and 64 KB each, hidden ones counted. That gives
 * 78 at 1440p, where a clip reached 63.9 without its hidden ones. */
#define AVD_PACE_SETUP_NS 300000u
#define AVD_PACE_HEVC_BLOCKS_S 3970000u
#define AVD_PACE_HEVC10_BLOCKS_S 3176000u
#define AVD_PACE_VP9_BLOCKS_S 1150000u

struct avd_pace {
    uint64_t due;   /* of the picture in work, 0 for none */
    uint64_t free;  /* when it ended the one before, 0 if it had to wait since */
};

/* True once the picture in work is finished. Ask again for the same one. */
static inline bool avd_pace_done(struct avd_pace *p, uint64_t now, unsigned width, unsigned height, uint32_t blocks_s)
{
    if (!p->due) {
        uint64_t blocks = (uint64_t)((width + 15) / 16) * ((height + 15) / 16);
        /* The time that the host takes for the pixels does not come on top. */
        p->due = (p->free ? p->free : now) + AVD_PACE_SETUP_NS + avd_duration(blocks, blocks_s);
    }
    return now >= p->due;
}

/* The picture was handed over, at once or after waiting for a store. A host
 * that is far behind gets no more than 100 ms to catch up. */
static inline void avd_pace_next(struct avd_pace *p, uint64_t now, bool waited)
{
    *p = (struct avd_pace){.free = waited || now - p->due > 100000000 ? now : p->due};
}

/* The decoder ran out of input. */
static inline void avd_pace_idle(struct avd_pace *p)
{
    p->free = 0;
}

#endif
