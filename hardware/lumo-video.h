/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Observe the input the guest routed to the converter. A test source
 * must be sampled by the firmware and selected under a clear cover. The
 * main path carries decoded video instead of HDMI while its capture block
 * (lumo-feed.h) selects the decoder.
 * The monitor is host-only, outside emulated physical memory. When the
 * host sets a socket's motion bit, the converter advances the target
 * once per picture counted from the selected receiver's vertical edges. */
#ifndef LUMO_VIDEO_H
#define LUMO_VIDEO_H

#include "lumo-feed.h"

static inline uint32_t sx7a_routed_source(SX7Frcx *f, uint8_t *video)
{
    uint32_t sampled = 0;
    if (f->route == 5) {
        uint32_t clock = sx7_get(video, SX7A_RX_CLOCK, 4);
        unsigned number = clock >> 16;
        if (number && number <= 4 && sx7_get(video, SX7A_RX_READ, 4) == clock) {
            sampled = clock;
        }
    } else if (f->route == 6 && f->sampled && f->sampled == f->hdmi.stable) {
        sampled = (5u << 16) | f->sampled;
    }
    if (sampled) {
        unsigned port = (sampled >> 16) - 1;
        unsigned word = sampled & 0xffff;
        if (!sx7a_source_valid(port, word) || sx7_get(video, SX7A_SOURCE(port), 4) != word ||
            !(sx7_get(video, SX7A_CABLES, 4) & (1u << port))) {
            sampled = 0;
        }
    }
    /* The main chip blanks while retuning and then explicitly removes
     * the cover. HDMI 5 also changes timing while the cover stays clear.
     * Require the new 0506 read in that case, even with the same plug. */
    if (!sampled || f->blank_argb || !f->blank_requests) {
        f->accepted = 0;
    } else if (f->route == 6 || f->blank_requests != f->cover_seen) {
        f->accepted = sampled;
    }
    f->cover_seen = f->blank_requests;
    return sampled == f->accepted ? sampled : 0;
}

/* Use the selected receiver's vertical edges, never the desktop clock.
 * HDMI 1-4 are reported by the MIPS process. Skip a torn or stale report.
 * Weave one test picture per two fields for an interlaced signal. */
static uint64_t sx7a_picture_number(uint8_t *video, uint32_t key)
{
    unsigned at = (key >> 16) == 5 ? SX7A_HDMI5_EDGES : SX7A_RX_EDGES;
    uint32_t tag = sx7_get(video, at, 4);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint32_t source = sx7_get(video, at + 4, 4);
    uint64_t count = sx7_get(video, at + 8, 4);
    count |= (uint64_t)sx7_get(video, at + 12, 4) << 32;
    uint32_t end = sx7_get(video, at + 36, 4);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (!tag || source != key || !count || tag != end || tag != sx7_get(video, at, 4)) {
        return 0;
    }
    return 1 + ((count - 1) >> (SX7A_MODE(key)->flags & 1));
}

static void sx7a_publish_pattern(SX7Frcx *f, uint8_t *video, uint32_t key)
{
    uint32_t *mem = f->monitor;
    bool changed = f->presented != key;
    uint64_t picture = 0;
    if (key && (__atomic_load_n(mem + 5, __ATOMIC_ACQUIRE) & (1u << ((key >> 16) - 1)))) {
        picture = sx7a_picture_number(video, key);
        if (!changed && !picture) {
            return;
        }
    }
    if (!changed && picture == f->picture) {
        return;
    }

    /* Words 0 and 1 identify the lock. Word 2 is odd during a write,
     * words 3-4 are the receiver picture (zero for the static chart).
     * Only word 5 is written by the host. A cover invalidates the lock
     * even when the next source has exactly the same timing. */
    __atomic_store_n(mem + 2, f->publication + 1, __ATOMIC_SEQ_CST);
    uint32_t *out = mem + SX7A_PATTERN_OFFSET / 4;
    if (changed) {
        __atomic_store_n(mem, 0, __ATOMIC_SEQ_CST);
        f->picture = 0;
        size_t capacity = (SX7A_PATTERN_MIB * 1048576u - SX7A_PATTERN_OFFSET) / 4;
        if (key && !sx7a_pattern(out, capacity, (key >> 16) - 1, key & 0xffff)) {
            key = 0;
            picture = 0;
        }
        mem[1] = key;
        if (key && ++f->sequence == 0) {
            ++f->sequence;
        }
    }
    if (key && picture != f->picture) {
        sx7a_move_target(out, (key >> 16) - 1, key & 0xffff, f->picture, picture);
    }
    f->picture = picture;
    mem[3] = picture;
    mem[4] = picture >> 32;
    __atomic_store_n(mem, key ? f->sequence : 0, __ATOMIC_RELEASE);
    f->publication += 2;
    __atomic_store_n(mem + 2, f->publication, __ATOMIC_RELEASE);
}

static void sx7a_video_tick(SX7Frcx *f, uint8_t *video, uint8_t *bus)
{
    uint32_t key = sx7a_routed_source(f, video);
    /* A locked cable stays accepted behind decoded video or while the
     * main link is down. Neither condition can show it on the panel. */
    if (f->route == 5 && (sx7a_feed_selected(bus) || frcx_unlocked(f))) {
        key = 0;
    }
    if (sx7_get(video, SX7A_FRC_SOURCE, 4) != f->route) {
        sx7_put(video, SX7A_FRC_SOURCE, 4, f->route);
    }
    if (sx7_get(video, SX7A_FRC_SIZE, 4) != f->ssr_size) {
        sx7_put(video, SX7A_FRC_SIZE, 4, f->ssr_size);
    }
    if (f->monitor && (key || f->presented)) {
        sx7a_publish_pattern(f, video, key);
    }
    if (f->presented != key) {
        sx7_put(video, SX7A_FRC_ACTIVE, 4, key);
        f->presented = key;
    }
}

#endif
