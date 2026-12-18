/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Observe the input the guest routed to the converter. A test source
 * must be sampled by the firmware and selected under a clear cover.
 * The monitor is host-only, outside emulated physical memory. */
#ifndef LUMO_VIDEO_H
#define LUMO_VIDEO_H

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

static void sx7a_video_tick(SX7Frcx *f, uint8_t *video)
{
    uint32_t key = sx7a_routed_source(f, video);
    if (sx7_get(video, SX7A_FRC_SOURCE, 4) != f->route) {
        sx7_put(video, SX7A_FRC_SOURCE, 4, f->route);
    }
    if (sx7_get(video, SX7A_FRC_SIZE, 4) != f->ssr_size) {
        sx7_put(video, SX7A_FRC_SIZE, 4, f->ssr_size);
    }
    if (f->presented == key) {
        return;
    }
    if (f->monitor) {
        /* Invalidate before changing pixels. The reader compares the
         * sequence on both sides of its copy and retries if it changed. */
        uint32_t *mem = f->monitor;
        __atomic_store_n(mem, 0, __ATOMIC_SEQ_CST);
        if (key) {
            uint32_t *out = mem + SX7A_PATTERN_OFFSET / 4;
            size_t capacity = (SX7A_PATTERN_MIB * 1048576u - SX7A_PATTERN_OFFSET) / 4;
            if (sx7a_pattern(out, capacity, (key >> 16) - 1, key & 0xffff)) {
                mem[1] = key;
                if (++f->sequence == 0) {
                    ++f->sequence;
                }
                __atomic_store_n(mem, f->sequence, __ATOMIC_RELEASE);
            }
        }
    }
    sx7_put(video, SX7A_FRC_ACTIVE, 4, key);
    f->presented = key;
}

#endif
