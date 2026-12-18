/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Receiver observations on the host-only connector page. The timestamps
 * belong to the emulated receiver, independent of host window updates.
 * Keep both records separate, each with a single CPU writing to it. */
#ifndef LUMO_CADENCE_H
#define LUMO_CADENCE_H

static inline void sx7a_report_edges(uint8_t *video, uint32_t address, const SX7Receiver *rx)
{
    /* The reader checks both markers and re-reads the first after copying.
     * Change it before writing any data. Zero is an empty slot. */
    uint32_t tag = sx7_get(video, address, 4) + 1u;
    if (!tag) {
        tag = 1;
    }
    sx7_put(video, address, 4, tag);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint32_t source = rx->stable ? ((rx->port + 1) << 16) | rx->stable : 0;
    uint64_t ns = rx->edges ? rx->last - rx->first : 0;
    sx7_put(video, address + 4, 4, source);
    sx7_put(video, address + 8, 4, rx->edges);
    sx7_put(video, address + 12, 4, rx->edges >> 32);
    sx7_put(video, address + 16, 4, ns);
    sx7_put(video, address + 20, 4, ns >> 32);
    sx7_put(video, address + 24, 4, rx->sampled_edges);
    sx7_put(video, address + 28, 4, rx->posted);
    sx7_put(video, address + 32, 4, rx->cleared);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sx7_put(video, address + 36, 4, tag);
}

#endif
