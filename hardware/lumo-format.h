/* SPDX-License-Identifier: GPL-2.0-or-later */
/* How an HDMI test source sends its picture: plain HDMI, HDR10 or DVI.
 *
 *   HDR10  10 bits per color, BT.2020 colorimetry in the AVI InfoFrame and
 *          a Dynamic Range and Mastering InfoFrame with the PQ curve. RGB,
 *          4:4:4 and 4:2:0 then need 5/4 of the link clock and name the
 *          depth in the General Control Packet. 4:2:2 always has room for
 *          12 bits, so there clock and depth code stay those of 8 bits.
 *   DVI    No packets at all, hence no format information and no sound.
 *
 * The host selects one format byte for each socket in SX7A_FORMAT. The
 * receiver of HDMI 1 to 4 (lumo-receiver.h) calls format_select() before it
 * samples a source and format_edge() at each vertical edge. The converter's
 * own receiver at HDMI 5 (lumo-frcx.h) only tells HDMI from DVI: the TV's
 * converter program has no code for the HDR InfoFrame.
 *
 * The registers' use comes from the stock display firmware. It selects the
 * InfoFrame's type, polls the received copy and divides the measured clock by
 * the depth. SX7A_FORMAT_READ tells the host which input's HDR InfoFrame was
 * read as a whole. The generated chart itself is not encoded with PQ. */
#ifndef LUMO_FORMAT_H
#define LUMO_FORMAT_H

#include "lumo-source.h"

#define SX7A_RX_CONTROL_EVENTS 0x19c0000eu /* bit 1: a new General Control Packet */
#define SX7A_RX_CONTROL_NEW    0x02u
#define SX7A_RX_DEPTH          0x19c00111u /* its depth code in the high four bits */
#define SX7A_RX_HDR_TYPE       0x19c001c0u /* the packet type that the firmware wants */
#define SX7A_RX_HDR            0x19c001c1u /* a copy of that packet */
#define SX7A_LINK_LIMIT        600000000u  /* Hz, HDMI 2.0 */

enum { SX7A_FORMAT_HDMI, SX7A_FORMAT_HDR10, SX7A_FORMAT_DVI }; /* also in sim/sx7a_format.py */

/* Type, version, length, checksum, then PQ, static metadata type 1, the
 * BT.2020 primaries (green, blue, red) and D65 in steps of 0.00002, 1000 and
 * 0.005 cd/m2 for the mastering display, and 1000 and 400 cd/m2 for the
 * brightest pixel and frame. */
static const uint8_t format_hdr[30] = {
    0x87, 1, 26, 0x91, 2, 0,
    0x34, 0x21, 0xaa, 0x9b, 0x96, 0x19, 0xfc, 0x08, 0x48, 0x8a, 0x08, 0x39,
    0x13, 0x3d, 0x42, 0x40, 0xe8, 0x03, 0x32, 0x00, 0xe8, 0x03, 0x90, 0x01,
};

static inline unsigned sx7a_format(uint8_t *video, unsigned port)
{
    return sx7_get(video, SX7A_FORMAT + (port & 4), 4) >> 8 * (port & 3) & 255;
}

static inline bool sx7a_deep(uint32_t word, unsigned format)
{
    return format == SX7A_FORMAT_HDR10 && SX7A_COLOR(word) != 1;
}

/* Clock on the cable. A source cannot exceed the limit and then sends nothing. */
static inline uint32_t sx7a_link_hz(uint32_t word, unsigned format)
{
    uint32_t hz = sx7a_tmds_hz(word);
    return sx7a_deep(word, format) ? hz + hz / 4 : hz;
}

/* The source at this port, or 0 if it cannot send the selected format. A
 * change of the format interrupts the signal, like a change of the mode. */
static inline uint32_t format_select(SX7Capture *c, unsigned format, uint32_t source)
{
    if (c->format != format) {
        c->format = format;
        c->rx = (SX7Receiver){.port = c->rx.port};
    }
    return source && sx7a_link_hz(source, format) > SX7A_LINK_LIMIT ? 0 : source;
}

/* BT.2020 belongs to the extended colorimetry of the AVI InfoFrame. */
static inline void format_avi(SX7Capture *c)
{
    uint8_t *p = c->avi;
    if (!p[0]) {
        return;
    }
    if (c->format == SX7A_FORMAT_DVI) {
        memset(p, 0, sizeof(c->avi));
    } else if (c->format == SX7A_FORMAT_HDR10) {
        uint8_t before = p[5] + p[6];
        p[5] |= 0xc0;
        p[6] |= 0x60;
        p[3] -= (uint8_t)(p[5] + p[6] - before);
    }
}

#endif
