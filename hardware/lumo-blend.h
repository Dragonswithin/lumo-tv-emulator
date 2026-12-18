/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ARM VBlender interrupt mask, latched status and clear strobes.
 * The panel cadence is provisional. The enabled planes share one frame clock. */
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
/* Host-only observations, after the connector page. A pulse on the
 * shared IRQ pin can represent several enabled sources and can occur
 * while an earlier source is still latched. Neither is a count of
 * interrupts serviced by Linux. */
#define BLEND_BOUNDARIES 0x6200u
#define BLEND_PULSES     0x6204u
#define BLEND_PENDING    0x6208u
#define BLEND_TIME_MS    0x620cu
#define BLEND_SOURCES    0x6210u
#define BLEND_CLEARS     0x6230u
#define BLEND_FIRST_MS   0x6250u
#define BLEND_SKIPPED    0x6254u
#define BLEND_MMIO       0x6258u
#define BLEND_FIRST_MASK 0x625cu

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

static bool blend_tick(SX7 *s, int64_t now)
{
    if (now < s->vblank) {
        return false;
    }
    uint32_t total_x = sx7_get(s->registers, TIMING_BASE + 0x34, 4);
    uint32_t total_y = sx7_get(s->registers, TIMING_BASE + 0x38, 4);
    uint32_t width = sx7_get(s->registers, TIMING_BASE + 0x3c, 4);
    uint32_t height = sx7_get(s->registers, TIMING_BASE + 0x40, 4);
    /* Always sample an OSD request, even when timing is already valid. */
    bool ready = false;
#ifdef LUMO_SX7B_DRAW
    ready = sx7b_refresh(s);
#elif defined(LUMO_SX7_RECOVERY)
    ready = recovery_flip(s);
#endif
    bool active = ready || (width && height && width < total_x && height < total_y);
    if (active) {
        uint32_t ctrl = sx7_get(s->registers, BLEND_MASK, 4);
        uint8_t status = sx7_get(s->registers, BLEND_STATUS, 1);
        blend_status(s, ctrl, status | (ctrl >> 8));
#ifdef LUMO_SX7A_488
        /* ge2d_dev requests rising edges on IRQ 116. The guest clears the
         * two mixer sources separately. If another frame lands between
         * those writes, one bit stays latched. Keep generating edges on
         * enabled frame boundaries even with an unconsumed prior bit. */
        uint8_t enabled = (ctrl >> 8) & ~(ctrl >> 16);
        uint64_t skipped = sx7a_frames_skipped(s->vblank, now);
        if (skipped) {
            sx7_put(s->video, BLEND_SKIPPED, 4, sx7_get(s->video, BLEND_SKIPPED, 4) + skipped);
        }
#ifdef LUMO_SX7B_DRAW
        /* The first completed primary switch, independent of whether
         * Linux has unmasked the shared distributor line. */
        if (!sx7_get(s->video, BLEND_FIRST_MS, 4) && (sx7_get(s->video, 0, 4) >> 2)) {
            sx7_put(s->video, BLEND_FIRST_MASK, 4, enabled);
            sx7_put(s->video, BLEND_FIRST_MS, 4, now / 1000000);
        }
#endif
        blend_count(s, BLEND_BOUNDARIES);
        if (enabled) {
            blend_count(s, BLEND_PULSES);
            blend_sources(s, BLEND_SOURCES, enabled);
            if (enabled & status) {
                blend_count(s, BLEND_PENDING);
            }
            qemu_irq_pulse(s->irq[BLEND_IRQ - 32]);
        }
        sx7_put(s->video, BLEND_TIME_MS, 4, now / 1000000);
#endif
    }
    s->vblank = sx7_next_frame(now);
    return active;
}

#ifdef LUMO_SX7A_488
/* A busy host can run guest MMIO before a due timer callback. The
 * physical mixer has already sampled the old configuration at that
 * boundary. Consume the edge before servicing an OSD, mixer or timing
 * access. A request arriving after it belongs to the following frame. */
static inline void sx7a_mixer_access(SX7 *s, uint32_t reg)
{
    if (reg - 0xf9500000u < 0x1000 || reg - 0xf9540000u < 0x2000 ||
        reg - (TIMING_BASE + 0x34) < 0x10) {
        if (blend_tick(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL))) {
            blend_count(s, BLEND_MMIO);
        }
    }
}
#endif

#endif
