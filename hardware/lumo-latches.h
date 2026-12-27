/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host history of accepted M60 mixer requests. Called just after each
 * plane samples its descriptor, still under the same device lock. The
 * timestamp is the scheduled raster edge, not the callback or the time a
 * host window happened to draw. No pixel reads or guest-visible writes.
 * sim/sx7a_latches.py reads the two independent rings. */
#ifndef LUMO_LATCHES_H
#define LUMO_LATCHES_H

static void sx7a_latch_edge(SX7 *s, bool secondary, bool menu, uint64_t skipped)
{
    uint8_t *v = s->video, *bus = s->registers;
    unsigned base = SX7A_LATCH_BASE + secondary * SX7A_LATCH_BANK;
    SX7Latches *history = &s->latches[secondary];
    const SX7Scan *scan = menu ? &s->menu : &s->picture;
    uint32_t raster = sx7a_scan_rate(scan->period) | (menu ? SX7A_LATCH_MENU : 0);
    uint32_t prior = history->prior, page = sx7_get(v, secondary * 4, 4);
    history->prior = page;
    if (!sx7_get(v, base, 4)) {
        sx7_put(v, base, 4, SX7A_LATCH_V1);
    }
    if (!(page & 3u)) {
        return; /* A disabled or invalid plane cannot start an interval. */
    }
    if (!(prior & 3u) || history->raster != raster) {
        history->raster = raster;
        history->segment++;
    }
    history->edges += 1 + skipped;
    history->skipped += skipped;
    if (page >> 2 == prior >> 2) {
        return; /* Holding a page. Even a same-address request advances the counter. */
    }

    uint32_t osd = secondary ? SX7B_OVERLAY + 0x800 :
                   sx7a_menu_page(bus) ? SX7_PRIMARY : SX7B_OVERLAY;
    uint32_t target = (sx7_get(bus, osd, 4) & 0xffff0000u) | (sx7_get(bus, osd + 4, 4) >> 16);
    unsigned at = base + 16 + (history->count % SX7A_LATCH_ROWS) * SX7A_LATCH_SIZE;
    uint64_t count = ++history->count;
    /* Mark the whole bank busy before overwriting even its oldest row.
     * The reader brackets its copy with equal, even header sequences. */
    sx7_put(v, base + 4, 4, count * 2 - 1);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sx7_put(v, at, 4, scan->last);
    sx7_put(v, at + 4, 4, (uint64_t)scan->last >> 32);
    sx7_put(v, at + 8, 4, page);
    sx7_put(v, at + 12, 4, sx7_get(bus, osd + 8, 4) << 4);
    sx7_put(v, at + 16, 4, sx7_get(bus, osd + 0x30, 4));
    sx7_put(v, at + 20, 4, target);
    sx7_put(v, at + 24, 4, (sx7_get(bus, osd + 0x10, 4) & 0xffffu) << 4);
    sx7_put(v, at + 28, 4, raster);
    sx7_put(v, at + 32, 4, history->segment);
    sx7_put(v, at + 36, 4, history->edges);
    sx7_put(v, at + 40, 4, history->skipped);
    sx7_put(v, base + 8, 4, count);
    sx7_put(v, base + 12, 4, count >> 32);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sx7_put(v, base + 4, 4, count * 2);
}

#endif
