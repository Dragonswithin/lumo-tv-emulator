/* SPDX-License-Identifier: GPL-2.0-or-later */
/* When each part of an M60-D1 boot first worked, for the board monitor.
 *
 * lumo-blend.h calls sx7a_startup_frame() at every frame of both rasters of
 * the ARM's mixer, under the device lock. It looks at the reports of the
 * other models: the first graphics pages, and for each HDMI port a readable
 * EDID, a locked source, the firmware's first reading of it and its route to
 * the panel. A time is that of the frame at which the state was seen.
 *
 * Every event has one slot, written once per boot: whether it came before,
 * during or after the first mask of the mixer's interrupt, the virtual time
 * in ns, the controller's ticks and, last, the version word. The page is for
 * the host only and is cleared with the main processors.
 * sim/sx7a_timing.py reads it. */
#ifndef LUMO_STARTUP_H
#define LUMO_STARTUP_H

#include "lumo-source.h"
#include "lumo-edid.h"
#include "lumo-frame-stats.h"

#define SX7A_STARTUP_V1 0x31545346u
#define SX7A_STARTUP_AT(i) (SX7A_STARTUP_BASE + 24u * (i))

enum {
    SX7A_FIRST_PRIMARY, SX7A_FIRST_OVERLAY,
    SX7A_FIRST_LOCK, SX7A_FIRST_READ = SX7A_FIRST_LOCK + 5,
    SX7A_FIRST_ROUTE = SX7A_FIRST_READ + 5, SX7A_FIRST_EDID = SX7A_FIRST_ROUTE + 5,
    SX7A_FIRST_COUNT = SX7A_FIRST_EDID + 5
};
_Static_assert(SX7A_STARTUP_AT(SX7A_FIRST_COUNT) <= SX7A_REFERENCE, "Startup times overlap clock");
_Static_assert(SX7A_REFERENCE + sizeof(SX7ClockPace) <= PANEL_PERIOD, "Clock overlaps the panel period");
_Static_assert(PANEL_BANK + 4u <= 0x7000u, "Panel rates and bank overlap I2C counters");

/* The GIC and mixer run under the ARM process's device lock. Sample
 * distributor state directly, even for a flip in the unmask millisecond.
 * The C52 publishes ticks at instruction batches on its own clock. */
static void sx7a_first_frame(SX7 *s, unsigned event, uint64_t now)
{
    uint8_t *v = s->video;
    unsigned at = SX7A_STARTUP_AT(event);
    if (sx7_get(v, at, 4)) {
        return;
    }
    uint32_t masks = sx7_get(v, SX7A_GIC_MIXER + MIX_DISABLES * 4, 4);
    bool enabled = sx7_get(v, SX7A_GIC_MIXER + MIX_ENABLED * 4, 4);
    uint32_t phase = !masks ? 0 : masks == 1 && !enabled ? 1 : 2;
    uint64_t ticks = s->controller.link ?
        __atomic_load_n(&s->controller.link->clock_ticks, __ATOMIC_ACQUIRE) : 0;
    sx7_put(v, at + 4, 4, phase);
    sx7_put(v, at + 8, 4, now);
    sx7_put(v, at + 12, 4, now >> 32);
    sx7_put(v, at + 16, 4, ticks);
    sx7_put(v, at + 20, 4, ticks >> 32);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sx7_put(v, at, 4, SX7A_STARTUP_V1);
}

static void sx7a_startup_frame(SX7 *s, uint64_t now, uint8_t enabled)
{
    uint8_t *v = s->video;
    /* A first flip in millisecond zero is valid. Use the version word
     * for presence, including when publishing the older counters. */
    if (!sx7_get(v, SX7A_STARTUP_AT(SX7A_FIRST_PRIMARY), 4) && (sx7_get(v, 0, 4) >> 2)) {
        sx7_put(v, BLEND_FIRST_MASK, 4, enabled);
        sx7_put(v, BLEND_FIRST_MS, 4, now / 1000000);
        sx7a_first_frame(s, SX7A_FIRST_PRIMARY, now);
    }
    if ((sx7_get(v, 4, 4) & 3u) == 1) { /* full overlay, excluding logo */
        sx7a_first_frame(s, SX7A_FIRST_OVERLAY, now);
    }
    /* EDID availability is a property of the TV even without a cable.
     * Match enable and validity on the same C52 switch channel. HDMI 5
     * has its own converter profile. Neither observation implies lock. */
    uint32_t ddc = sx7_get(v, SX7A_DDC_LINES, 4);
    unsigned ready = (ddc >> 4) & (ddc >> 8);
    for (unsigned port = 0; port < 4; ++port) {
        if (ready & sx7a_switch_lines(1u << port)) {
            sx7a_first_frame(s, SX7A_FIRST_EDID + port, now);
        }
    }
    if (sx7_get(v, SX7A_HDMI5_DISPLAY, 4) & SX7A_EDID_VALID) {
        sx7a_first_frame(s, SX7A_FIRST_EDID + 4, now);
    }
    for (unsigned aux = 0; aux < 2; ++aux) {
        unsigned clock = aux ? SX7A_HDMI5_CLOCK : SX7A_RX_CLOCK;
        uint32_t lock = sx7_get(v, clock, 4);
        unsigned number = lock >> 16;
        if (!lock || (aux ? number != 0 : number < 1 || number > 4)) {
            continue;
        }
        unsigned port = aux ? 4 : number - 1u;
        uint32_t source = lock & 0xffff;
        uint32_t read = sx7_get(v, aux ? SX7A_HDMI5_READ : SX7A_RX_READ, 4);
        if (!sx7a_source_valid(port, source) || sx7_get(v, SX7A_SOURCE(port), 4) != source ||
            !(sx7_get(v, SX7A_CABLES, 4) & (1u << port)) || sx7_get(v, clock, 4) != lock) {
            continue;
        }
        sx7a_first_frame(s, SX7A_FIRST_LOCK + port, now);
        if (read == lock) {
            sx7a_first_frame(s, SX7A_FIRST_READ + port, now);
            uint32_t key = (port + 1u) << 16 | source;
            if (sx7_get(v, SX7A_FRC_ACTIVE, 4) == key &&
                sx7_get(v, SX7A_FRC_SOURCE, 4) == (aux ? 6u : 5u)) {
                sx7a_first_frame(s, SX7A_FIRST_ROUTE + port, now);
            }
        }
    }
}

#endif
