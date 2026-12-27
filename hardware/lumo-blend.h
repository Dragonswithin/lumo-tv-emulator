/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The ARM mixer's shared interrupt 116 ("VBlender"): which sources may raise
 * it, their latched status, the clear strobes and the frames behind them.
 *
 * On the M60-D1 two rasters share the line. The picture mixer (source 3 in
 * the stock driver) runs at the rate that the display processor programs for
 * the panel. The menu layer is a separate block with its own raster and
 * clock (source 2). They drift past each other, and each switches the pages
 * of its own layers. Both rates were measured on a TV (docs/STARTUP.md,
 * "Mixer interrupt rates"). The phase between them on one board is not known.
 * The SX7B board and the recovery model use one 60 Hz clock for all sources.
 *
 * lumo-sx7.c calls blend_tick() from its poll timer, and
 * sx7a_mixer_access() before a guest access to a register that a due edge
 * would change. Both hold the device lock and use virtual nanoseconds. A
 * status bit stays set until the guest strobes its clear bit. The counters
 * go to the host-only page (lumo-frame-stats.h). */
#ifndef LUMO_SX7_BLEND_H
#define LUMO_SX7_BLEND_H

#define BLEND_MASK 0xf954180cu
#define BLEND_STATUS 0xf9541820u
#define BLEND_IRQ 116
#define TIMING_BASE 0xf9080000u

#ifdef LUMO_SX7B_DRAW
#include "lumo-flip.h"
#elif defined(LUMO_SX7_RECOVERY)
/* The early recovery model uses the ready bit on a fixed pair of
 * buffers. Its convention differs from the installed OSD's flip bit. */
static bool recovery_flip(SX7 *s)
{
    const uint32_t osd = 0xf9540000;
    const uint32_t control = sx7_get(s->registers, osd + 0x20, 4);
    const uint32_t base = sx7_get(s->registers, osd + 8, 4) & 0x0fffffffu;
    if (!(control & 0x100) || sx7_get(s->registers, osd + 0x30, 4) != 0x07800438 ||
        sx7_get(s->registers, osd + 0x10, 4) != 0x01e001e0 ||
        sx7_get(s->registers, osd + 0x58, 4) != base ||
        (base != 0x1f50000 && base != 0x1fce900)) {
        return false;
    }
    if (control & 0x800000) {
        sx7_put(s->registers, osd + 0x20, 4, control & ~0x800000u);
    }
    return true;
}
#endif

#ifdef LUMO_SX7A_488
#include "lumo-frame-stats.h"
#ifdef LUMO_SX7B_DRAW
#include "lumo-startup.h"
#include "lumo-latches.h"
#endif

static void blend_count(SX7 *s, unsigned at)
{
    sx7_put(s->video, at, 4, sx7_get(s->video, at, 4) + 1u);
}

static void blend_sources(SX7 *s, unsigned at, uint8_t bits)
{
    for (; bits; bits >>= 1, at += 4) {
        if (bits & 1u) {
            blend_count(s, at);
        }
    }
}
#endif

static void blend_status(SX7 *s, uint32_t ctrl, uint8_t status)
{
    status &= ~(ctrl >> 16);
    sx7_put(s->registers, BLEND_STATUS, 1, status);
#ifndef LUMO_SX7A_488
    const uint8_t mask = ctrl >> 8;
    qemu_set_irq(s->irq[BLEND_IRQ - 32], (mask & status) != 0);
#endif
}

static void blend_control(SX7 *s, uint32_t ctrl)
{
    uint8_t status = sx7_get(s->registers, BLEND_STATUS, 1);
#ifdef LUMO_SX7A_488
    /* Only a guest strobe that clears a pending bit counts. Holding
     * clear high over several boundaries cannot acknowledge them. */
    blend_sources(s, BLEND_CLEARS, status & (ctrl >> 16));
#endif
    blend_status(s, ctrl, status);
}

static inline void blend_write(SX7 *s, uint32_t reg, uint32_t value)
{
#ifdef LUMO_SX7A_488
    /* Acknowledge only strobes in the lanes written by this transaction. */
    if ((reg & ~3u) == BLEND_MASK) {
        blend_control(s, value << ((reg & 3u) * 8));
    }
#else
    if (reg == BLEND_MASK) {
        blend_control(s, value);
    }
#endif
}

/* The four timing words that the display processor gives the mixer. */
static bool blend_timing(uint8_t *bus)
{
    uint32_t total_x = sx7_get(bus, TIMING_BASE + 0x34, 4);
    uint32_t total_y = sx7_get(bus, TIMING_BASE + 0x38, 4);
    uint32_t width = sx7_get(bus, TIMING_BASE + 0x3c, 4);
    uint32_t height = sx7_get(bus, TIMING_BASE + 0x40, 4);
    return width && height && width < total_x && height < total_y;
}

#ifndef LUMO_SX7A_488
static bool blend_tick(SX7 *s, int64_t now)
{
    if (now < s->vblank) {
        return false;
    }
    /* Always sample an OSD request, even when timing is already valid. */
    bool ready = false;
#ifdef LUMO_SX7B_DRAW
    ready = sx7b_refresh(s, true);
#elif defined(LUMO_SX7_RECOVERY)
    ready = recovery_flip(s);
#endif
    bool active = ready || blend_timing(s->registers);
    if (active) {
        uint32_t ctrl = sx7_get(s->registers, BLEND_MASK, 4);
        uint8_t status = sx7_get(s->registers, BLEND_STATUS, 1);
        blend_status(s, ctrl, status | (ctrl >> 8));
    }
    s->vblank = sx7_next_frame(now);
    return active;
}
#else
/* The separate menu block. The stock driver writes the number of the last
 * line and of the last pixel, 0x0465 and 0x0897 for a 1080p page, which
 * makes 1126 lines of 2200 pixels. Bits 2-1 of the PLL byte select its
 * clock like bits 4-3 beside them select the panel's. At 148.5 MHz that
 * is 59.9467 Hz, the rate measured on a TV. Its 4K setting is unverified. */
#define MENU_GLOBAL 0xf9541800u
#define MENU_ENABLE 0x00c00000u
#define MENU_LINES  0xf9541874u
#define MENU_PIXELS 0xf9541878u
#define MENU_CLOCK  0xf500e892u
#define MENU_SOURCE 4u /* bit 2 of the mask, status and clear fields */

/* Zero while the block has no raster of its own. Its source and its page
 * then belong to the picture. A period outside 20 to 130 Hz is a raster
 * that the driver has not finished programming. */
static uint64_t sx7a_menu_period(uint8_t *bus)
{
    if ((sx7_get(bus, MENU_GLOBAL, 4) & MENU_ENABLE) != MENU_ENABLE) {
        return 0;
    }
    uint64_t lines = (sx7_get(bus, MENU_LINES, 4) & 0xffff) + 1;
    uint64_t pixels = (sx7_get(bus, MENU_PIXELS, 4) & 0xffff) + 1;
    uint64_t period = lines * pixels * sx7a_pixel_units(sx7_get(bus, MENU_CLOCK, 1) >> 1);
    return period >= SX7A_SCAN_60 * 60 / 130 && period <= SX7A_SCAN_60 * 3 ? period : 0;
}

/* One edge of a raster. ge2d_dev requests rising edges on this line and
 * clears its two sources separately. If the other raster's edge lands
 * between those writes, one bit stays latched. So pulse the line for every
 * enabled edge, even with an earlier bit still pending. */
static void sx7a_blend_edge(SX7 *s, uint8_t sources, int64_t now)
{
    uint32_t ctrl = sx7_get(s->registers, BLEND_MASK, 4);
    uint8_t status = sx7_get(s->registers, BLEND_STATUS, 1);
    uint8_t enabled = (ctrl >> 8) & ~(ctrl >> 16);
    blend_status(s, ctrl, status | ((ctrl >> 8) & sources));
#ifdef LUMO_SX7B_DRAW
    sx7a_startup_frame(s, now, enabled);
#endif
    enabled &= sources;
    if (enabled) {
        blend_count(s, BLEND_PULSES);
        blend_sources(s, BLEND_SOURCES, enabled);
        if (enabled & status) {
            blend_count(s, BLEND_PENDING);
        }
        qemu_irq_pulse(s->irq[BLEND_IRQ - 32]);
    }
    sx7_put(s->video, BLEND_TIME_MS, 4, now / 1000000);
}

static bool sx7a_menu_tick(SX7 *s, int64_t now, uint64_t period)
{
    if (!period || !s->menu.next) {
        /* The first edge ends the first whole frame. */
        s->menu = (SX7Scan){0};
        if (period) {
            s->menu.next = sx7a_after_ns(now, (period + SX7A_SCAN_UNITS - 1) / SX7A_SCAN_UNITS);
        }
        sx7_put(s->video, BLEND_RATES + 4, 4, sx7a_scan_rate(period));
        return false;
    }
    uint64_t skipped;
    if (sx7a_scan_edge(&s->menu, now, period, &skipped) < 0) {
        return false;
    }
#ifdef LUMO_SX7B_DRAW
    if (sx7a_menu_page(s->registers)) {
        sx7b_latch(s->registers, s->video, false);
        sx7a_latch_edge(s, false, true, skipped);
    }
#endif
    sx7a_blend_edge(s, MENU_SOURCE, now);
    sx7_put(s->video, BLEND_RATES + 4, 4, sx7a_scan_rate(period));
    return true;
}

/* The display processor publishes the panel's period at every frame. Until
 * it has, and for a panel without a known rate, that is 60 Hz. */
static bool sx7a_picture_tick(SX7 *s, int64_t now, bool menu)
{
    uint64_t period = __atomic_load_n((uint64_t *)(s->video + PANEL_PERIOD), __ATOMIC_RELAXED);
    uint64_t skipped;
    if (!period) {
        period = SX7A_SCAN_60;
    }
    if (sx7a_scan_edge(&s->picture, now, period, &skipped) < 0) {
        return false;
    }
    /* Always sample an OSD request, even when timing is already valid. */
    bool ready = false;
#ifdef LUMO_SX7B_DRAW
    bool primary = !menu || !sx7a_menu_page(s->registers);
    ready = sx7b_refresh(s, primary);
    if (primary) {
        sx7a_latch_edge(s, false, false, skipped);
    }
    sx7a_latch_edge(s, true, false, skipped);
#endif
    if (!ready && !blend_timing(s->registers)) {
        return false;
    }
    if (skipped) {
        sx7_put(s->video, BLEND_SKIPPED, 4, sx7_get(s->video, BLEND_SKIPPED, 4) + skipped);
    }
    blend_count(s, BLEND_BOUNDARIES);
    sx7a_blend_edge(s, menu ? (uint8_t)~MENU_SOURCE : 0xff, now);
    sx7_put(s->video, BLEND_RATES, 4, sx7a_scan_rate(period));
    return true;
}

static bool blend_tick(SX7 *s, int64_t now)
{
    uint64_t period = sx7a_menu_period(s->registers);
    bool menu = sx7a_menu_tick(s, now, period);
    bool picture = sx7a_picture_tick(s, now, period != 0);
    return menu || picture;
}

/* A busy host can run guest MMIO before a due timer callback. The
 * physical mixer has already sampled the old configuration at that
 * boundary. Consume the edge before servicing an OSD, mixer or timing
 * access. A request arriving after it belongs to the following frame. */
static inline void sx7a_mixer_access(SX7 *s, uint32_t reg)
{
    if (reg - 0xf9500000u < 0x1000 || reg - 0xf9540000u < 0x2000 ||
        reg - (TIMING_BASE + 0x34) < 0x10 || (reg & ~3u) == (MENU_CLOCK & ~3u)) {
        if (blend_tick(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL))) {
            blend_count(s, BLEND_MMIO);
        }
    }
}
#endif

#endif
