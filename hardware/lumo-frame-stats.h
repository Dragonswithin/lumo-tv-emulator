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
 * clock starts independently of the application processor's mixer. */
#define PANEL_FRAMES   0x6260u
#define PANEL_SKIPPED  0x6264u
#define PANEL_MMIO     0x6268u
#define PANEL_TIME_MS  0x626cu
#define PANEL_LATCHED  0x6270u
#define PANEL_CLEARED  0x6274u
#define CAPTURE_MMIO   0x6278u

#endif
