/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host side of the M60-D1 cable harness in sx7video. This page is
 * never mapped into guest memory. The desktop owns CABLES, SOURCE, AUDIO_MODE
 * the first word of HDCP and FORMAT.
 * The display and converter models each own separate observations. */
#ifndef LUMO_CONNECTORS_H
#define LUMO_CONNECTORS_H

#define SX7A_CABLES         0x6000u
#define SX7A_HPD_LINES      0x6004u
#define SX7A_HDMI5_NOTE     0x6008u
#define SX7A_HDMI5_DISPLAY  0x600cu
#define SX7A_HDMI5_5V       (1u << 4)
#define SX7A_SOURCE(i)      (0x6010u + 4u * (i)) /* zero based */
#define SX7A_HDMI5_CLOCK    0x6024u
#define SX7A_HDMI5_READ     0x6028u
#define SX7A_RX_CLOCK       0x602cu
#define SX7A_RX_READ        0x6030u
#define SX7A_FRC_SOURCE     0x6034u
#define SX7A_FRC_SIZE       0x6038u
#define SX7A_FRC_ACTIVE     0x603cu
#define SX7A_RX_EDGES       0x6040u
#define SX7A_HDMI5_EDGES    0x6080u
#define SX7A_DDC_LINES      0x60c0u
#define SX7A_CLOCKS         0x60c4u /* sources sending a clock, receiver switch order */
#define SX7A_AVI_READ       0x60d0u
#define SX7A_FRC_CAPS       0x6100u
#define SX7A_RX_STEREO(i)   (0x6140u + 4u * (i)) /* C52 channel order */
#define SX7A_AUDIO_MODE(i)  (0x6150u + 4u * (i)) /* physical socket order */
#define SX7A_HDMI5_STATUS   0x6164u
#define SX7A_AUDIO_REPORT   0x6170u
#define SX7A_HDCP           0x61b0u /* a kind per byte for HDMI 1 to 4, then a report word each */
#define SX7A_FORMAT         0x61c4u /* a byte per socket, see lumo-format.h */
#define SX7A_FORMAT_READ    0x61ccu /* the input whose HDR InfoFrame was read */
#define SX7A_HARNESS_END    0x61d0u

/* The four SX7 switch channels are wired to HDMI 2, 3, 1, 4, in
 * that order. HDMI 5 is on the FRCX, outside this register. */
static inline unsigned sx7a_switch_lines(unsigned ports)
{
    return ((ports >> 1) & 3u) | ((ports & 1u) << 2) | (ports & 8u);
}

#endif
