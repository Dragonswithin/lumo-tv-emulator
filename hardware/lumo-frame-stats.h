/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Shared layout of the host-only timing page. No guest registers. */
#ifndef LUMO_FRAME_STATS_H
#define LUMO_FRAME_STATS_H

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

/* Only the display processor writes this part of the host page. Its
 * clock starts independently of the application processor's mixer, so
 * the mixer can take over a rate from it but not a phase. */
#define PANEL_FRAMES   0x6260u
#define PANEL_SKIPPED  0x6264u
#define PANEL_MMIO     0x6268u
#define PANEL_TIME_MS  0x626cu
#define PANEL_LATCHED  0x6270u
#define PANEL_CLEARED  0x6274u
#define CAPTURE_MMIO   0x6278u
/* 0x627c is not used. */

/* The GIC owns these words. The ARM mixer samples the distributor
 * state when the first page switch completes, before raising IRQ 116. */
#define SX7A_GIC_MIXER 0x6280u
enum {
    MIX_ENABLES, MIX_DISABLES, MIX_ENABLED, MIX_RISES,
    MIX_MASKED, MIX_PENDING, MIX_EDGE, MIX_NO_TARGET,
    MIX_CPU0, MIX_CPU1, MIX_CPU2, MIX_CPU3,
    MIX_DISABLE_MS, MIX_RESUME_MS, MIX_WHILE_OFF, MIX_FIRST_ACK_MS,
    MIX_RESUME_ACK_MS, MIX_RESUME_SUBMS_NS, MIX_ACK_SUBMS_NS,
    MIX_RISES_TO_ACK, MIX_ACK_READY,
    MIX_OFF_BOUNDARIES, MIX_OFF_SKIPPED, MIX_OFF_PENDING,
    MIX_OFF_PANEL, MIX_OFF_PANEL_SKIPPED, MIX_OFF_PANEL_LATCHED,
    MIX_OFF_PANEL_CLEARED, MIX_LOCKS_BEFORE, MIX_LOCKS_AFTER,
    MIX_DISABLE_SUBMS_NS, MIX_INTERVAL_READY, MIX_WORDS
};
_Static_assert(SX7A_GIC_MIXER + 4u * MIX_WORDS <= 0x6300u,
               "IRQ report overlaps the Utgard counters");

#define SX7A_MASK_RX      0x6b00u
#define SX7A_STARTUP_BASE 0x6b40u

/* Behind the processors' common clock (lumo-clock.h). The panel gives the
 * ARM mixer its period as a native 64-bit count of SX7Scan units. The rates
 * are for the board monitor, in thousandths of a hertz. The mixer reports
 * the picture and the menu layer, which is zero while it has no raster of
 * its own. The display processor reports processor A and the panel. Zero
 * for processor A means that both share the 60 Hz clock. */
#define PANEL_PERIOD 0x6f10u
#define BLEND_RATES  0x6f18u
#define PANEL_RATES  0x6f20u

#endif
