/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7A input capture. The switch and timing counters feed the MIPS
 * firmware. HDMI 5 has its own receiver in the FRCX. A source can ask
 * for copy protection (lumo-hdcp.h), but nothing is encrypted. It can
 * send HDR10 or plain DVI (lumo-format.h).
 * Decoded video reaches the same capture interrupt through lumo-feed.h. */
#ifndef LUMO_RECEIVER_H
#define LUMO_RECEIVER_H

#include "lumo-cadence.h"

#define SX7A_RX_MODE    0x19c00000u
#define SX7A_RX_SEARCH  0x40u
#define SX7A_RX_STATUS  0x19c00001u
#define SX7A_RX_LINK    0x19c00007u
#define SX7A_RX_HDMI    0x08u
#define SX7A_RX_DVI     0x20u
#define SX7A_RX_EVENTS  0x19c0000eu
#define SX7A_RX_INFO    0x19c0000fu
#define SX7A_RX_AVI     0x02u
#define SX7A_RX_PACKET  0x19c00112u
#define SX7A_RX_DATA    (SX7A_RX_PACKET + 1)
#define SX7A_RX_COUNT   0x19c000cau
#define SX7A_RX_SIZE    0x19c000e0u
#define SX7A_CAP_ENABLE 0x19900fc8u
#define SX7A_CAP_CLEAR  0x19900fccu
#define SX7A_CAP_STATUS 0x19900fe0u
#define SX7A_CAP_IRQ    33u
#define SX7A_CAP_EVENTS 0x83u

#include "lumo-feed.h"
#include "lumo-format.h"
#include "lumo-hdcp.h"
#include "lumo-hdmi-audio.h"

/* The display CPU reads the reciprocal clock as four little-endian
 * bytes. Each horizontal/vertical measurement that follows is MSB first.
 * The receiver measures pairs of pixels for 4:2:0. The driver also
 * divides the frame heights by two for interlace. */
static void sx7a_measure(SX7Media *s, uint32_t word)
{
    sx7a_avi(&s->capture, word);
    format_avi(&s->capture);
    uint8_t timing[17] = {0};
    uint32_t count = 0;
    if (word) {
        const SX7Timing *m = SX7A_MODE(word);
        uint32_t hz = sx7a_link_hz(word, s->capture.format);
        count = (UINT64_C(6553600000000) + hz / 2) / hz;
        unsigned shift = SX7A_COLOR(word) == 3;
        unsigned width = m->width >> shift;
        unsigned cols = sx7a_columns(m) >> shift;
        unsigned rows = sx7a_rows(m);
        unsigned sync = m->hs >> shift;
        unsigned front = m->hf >> shift;
        unsigned blank = cols - width, vblank = m->vf + m->vs + m->vb;
        unsigned vstart = m->vs + m->vb;
        timing[0] = cols >> 8;
        timing[1] = cols;
        timing[2] = rows >> 8;
        timing[3] = rows;
        timing[4] = width >> 8;
        timing[5] = width;
        timing[6] = m->height >> 8;
        timing[7] = m->height;
        timing[8] = sync >> 8;
        timing[9] = sync;
        timing[10] = m->vs;
        /* The display firmware subtracts the sync and the front porch from
         * the blank to find a row's first pixel. It scales these widths like
         * the active one, but not the number in bytes 11 and 13, which
         * therefore counts rows. Read in the firmware, not measured. */
        timing[11] = (blank >> 8) | (vblank >> 8) << 4;
        timing[12] = blank;
        timing[13] = vblank;
        timing[14] = (front >> 8) | ((vstart & 128) >> 3) |
                     ((m->flags & 2) << 5) | ((m->flags & 4) << 5);
        timing[15] = front;
        timing[16] = (vstart & 127) | ((m->flags & 1) << 7);
    }
    for (unsigned i = 0; i < 4; ++i) {
        sx7_put(s->registers, SX7A_RX_COUNT + i, 1, (count >> (8 * i)) & 255);
    }
    for (unsigned i = 0; i < sizeof(timing); ++i) {
        sx7_put(s->registers, SX7A_RX_SIZE + i, 1, timing[i]);
    }
}

/* A source without packets leaves no InfoFrame behind, and one that starts to
 * send them raises an event for the depth. The HDR InfoFrame arrives with the
 * first edge after the firmware has asked for its type. */
static void format_edge(SX7Media *s)
{
    SX7Capture *c = &s->capture;
    unsigned depth = sx7a_deep(c->rx.stable, c->format) ? 0x50 : 0;
    bool hdr = c->rx.stable && format_is_hdr(c->format) && sx7_get(s->registers, SX7A_RX_HDR_TYPE, 1) == format_hdr[0];

    if (sx7_get(s->registers, SX7A_RX_DEPTH, 1) != depth) {
        unsigned events = sx7_get(s->registers, SX7A_RX_CONTROL_EVENTS, 1);
        sx7_put(s->registers, SX7A_RX_DEPTH, 1, depth);
        sx7_put(s->registers, SX7A_RX_CONTROL_EVENTS, 1, events | SX7A_RX_CONTROL_NEW);
    }
    uint8_t type = hdr ? format_hdr[0] : 0, curve = hdr ? format_byte(c->format, 4) : 0;
    if (sx7_get(s->registers, SX7A_RX_HDR, 1) != type || sx7_get(s->registers, SX7A_RX_HDR + 4, 1) != curve) {
        for (unsigned i = 0; i < sizeof(format_hdr); ++i) {
            sx7_put(s->registers, SX7A_RX_HDR + i, 1, hdr ? format_byte(c->format, i) : 0);
        }
        c->hdr_next = 0;
        sx7_put(s->video, SX7A_FORMAT_READ, 4, 0);
    }
}

static inline void format_read(SX7Media *s, unsigned index)
{
    SX7Capture *c = &s->capture;
    if (!c->measured || sx7_get(s->registers, SX7A_RX_HDR, 1) != format_hdr[0]) {
        return;
    }
    c->hdr_next = !index ? 1 : index == c->hdr_next ? index + 1 : 0;
    if (c->hdr_next == sizeof(format_hdr)) {
        sx7_put(s->video, SX7A_FORMAT_READ, 4, c->measured);
    }
}

static inline uint32_t sx7a_packet_read(SX7Media *s, unsigned reg, uint32_t value)
{
    SX7Capture *c = &s->capture;
    value = hdcp_read(s, reg, value);
    if (reg - SX7A_RX_HDR < sizeof(format_hdr)) {
        format_read(s, reg - SX7A_RX_HDR);
        return value;
    }
    if (reg == SX7A_RX_FS) {
        return (value & 0x8f) | sx7a_audio_register(s, reg);
    }
    if (reg - SX7A_RX_N < 6 || reg == SX7A_RX_FREQ) {
        /* Only the low nibble is part of the rate and each 20-bit
         * counter's high byte. Leave unrelated bits in the register file. */
        unsigned mask = reg == SX7A_RX_FREQ || reg == SX7A_RX_N + 2 || reg == SX7A_RX_CTS + 2 ? 0x0f : 0xff;
        return (value & ~mask) | sx7a_audio_register(s, reg);
    }
    unsigned index = reg - SX7A_RX_DATA;
    if (index >= sizeof(c->avi)) {
        return value;
    }
    unsigned type = sx7_get(s->registers, SX7A_RX_PACKET, 1);
    if (type == 0x84) {
        return sx7a_audio_packet(s, index);
    }
    if (type == 0x82) {
        /* The 488 driver reads from the packet type through data byte 13
         * in order. Only publish the first complete read of this lock.
         * The source packet is immutable for the duration of the lock. */
        if (c->measured && c->avi_next < sizeof(c->avi)) {
            c->avi_next = !index ? 1 : index == c->avi_next ? index + 1 : 0;
            if (c->avi_next == sizeof(c->avi)) {
                memcpy(s->video + SX7A_AVI_READ + 4, c->avi, sizeof(c->avi));
                __atomic_thread_fence(__ATOMIC_RELEASE);
                sx7_put(s->video, SX7A_AVI_READ, 4, c->measured);
            }
        }
        return c->avi[index];
    }
    return value;
}

/* The receiver driver writes ff at initialization and writes the
 * observed bits back after polling. Storing those writes as ordinary
 * memory would permanently report every kind of packet as received. */
static inline uint32_t sx7a_receiver_write(SX7Media *s, unsigned reg, uint32_t value)
{
    value = hdcp_write(s, reg, value);
    if (reg == SX7A_RX_PACKET) {
        if (s->capture.avi_next < sizeof(s->capture.avi)) {
            s->capture.avi_next = 0;
        }
        s->capture.audio.next = 0;
    }
    /* Inferred from the 488 display driver's search sequence. It can
     * acknowledge HDMI, then restart detection (f0 -> b0) while the
     * very same clock is still present. Re-arm on the falling edge of
     * bit 6. A write alone cannot supply a packet or change the PLL. */
    if (reg == SX7A_RX_MODE) {
        if (value & SX7A_RX_SEARCH) {
            s->capture.detect_pending = false;
        } else if (sx7_get(s->registers, reg, 1) & SX7A_RX_SEARCH) {
            s->capture.detect_pending = s->capture.rx.stable != 0;
        }
    }
    if (reg == SX7A_RX_LINK || reg == SX7A_RX_EVENTS || reg == SX7A_RX_INFO) {
        return sx7_get(s->registers, reg, 1) & ~value;
    }
    return value;
}

/* Record an actual read of the four clock and eight dimension bytes.
 * Never substitute the host selection for what the firmware sampled. */
static inline void sx7a_measurement_read(SX7Media *s, unsigned reg, unsigned size)
{
    SX7Capture *c = &s->capture;
    if (!c->measured || c->read_mask == 0xfff) {
        return;
    }
    for (unsigned i = 0; i < size; ++i) {
        unsigned a = reg + i;
        if (a - SX7A_RX_COUNT < 4) {
            c->read_mask |= 1u << (a - SX7A_RX_COUNT);
        } else if (a - SX7A_RX_SIZE < 8) {
            c->read_mask |= 16u << (a - SX7A_RX_SIZE);
        }
    }
    if (c->read_mask == 0xfff) {
        sx7_put(s->video, SX7A_RX_READ, 4, c->measured);
    }
}

static inline unsigned sx7a_cap_enabled(SX7Media *s)
{
    return (sx7_get(s->registers, SX7A_CAP_ENABLE, 4) >> 8) & SX7A_CAP_EVENTS;
}

/* Input 33 handles capture sync, virtual sync and data enable. The
 * driver clears the high status byte with a strobe one byte lower.
 * The three sub-frame events currently share a vertical edge. Returns
 * true when no event was still waiting for the driver. */
static bool sx7a_capture_post(SX7Media *s, int64_t edge)
{
    unsigned enabled = sx7a_cap_enabled(s);
    if (!enabled) {
        return false;
    }
    uint32_t saved = sx7_get(s->registers, SX7A_CAP_STATUS, 4);
    sx7_put(s->registers, SX7A_CAP_STATUS, 4, saved | (enabled << 24));
    sx7_put(s->registers, PROC_A + 0x64, 4, sx7a_video_stamp(edge));
    return !((saved >> 24) & enabled);
}

static void sx7a_capture_edge(SX7Media *s, int64_t edge)
{
    const bool dvi = s->capture.format == SX7A_FORMAT_DVI;
    if (s->capture.detect_pending) {
        unsigned link = sx7_get(s->registers, SX7A_RX_LINK, 1);
        sx7_put(s->registers, SX7A_RX_LINK, 1, link | (dvi ? SX7A_RX_DVI : SX7A_RX_HDMI));
        s->capture.detect_pending = false;
    }
    unsigned info = sx7_get(s->registers, SX7A_RX_INFO, 1);
    if (s->capture.audio.mode) {
        sx7a_audio_edge(s);
        info |= SX7A_RX_AUDIO;
    }
    sx7_put(s->registers, SX7A_RX_INFO, 1, info | (dvi ? 0 : SX7A_RX_AVI));
    format_edge(s);
    /* A cable stays locked behind another selected source. */
    if (!s->feed.next && sx7a_capture_post(s, edge)) {
        ++s->capture.rx.posted;
    }
}

static void sx7a_receiver(SX7Media *s, unsigned lines, int64_t now)
{
    static const uint8_t ports[] = {1, 2, 0, 3};
    SX7Capture *c = &s->capture;
    unsigned channel = sx7_get(s->registers, SX7A_RX_SELECT, 1);
    unsigned port = channel < 4 ? ports[channel] : 4;
    bool powered = channel < 4 && (lines & (1u << channel));
    uint32_t source = 0;
    /* The test source starts only on a high hot-plug pin with readable
     * display data. A request to the C52 can precede either condition. */
    unsigned ddc = sx7_get(s->video, SX7A_DDC_LINES, 4);
    unsigned present = lines & ddc & (ddc >> 4) & (ddc >> 8);
    /* Each connected PC sees its own pins, even when another port
     * feeds the shared clock recovery and timing hardware. */
    uint32_t clocks = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t word = sx7a_drive(&c->drive_at[i], present & (1u << i), now)
                            ? sx7_get(s->video, SX7A_SOURCE(ports[i]), 4) : 0;
        clocks |= (uint32_t)(word != 0) << i;
        if (i == channel) {
            source = word;
        }
    }
    if (sx7_get(s->video, SX7A_CLOCKS, 4) != clocks) {
        sx7_put(s->video, SX7A_CLOCKS, 4, clocks);
    }
    source = format_select(c, port < 4 ? sx7a_format(s->video, port) : 0, source);
    uint32_t stable = sx7a_sample(&c->rx, port, source, now);
    uint32_t measured = stable ? ((port + 1) << 16) | stable : 0;
    bool changed = measured != c->measured;
    if (changed) {
        c->measured = measured;
        c->read_mask = 0;
        c->avi_next = c->hdr_next = 0;
        sx7_put(s->video, SX7A_AVI_READ, 4, 0);
        sx7_put(s->video, SX7A_FORMAT_READ, 4, 0);
        sx7a_measure(s, stable);
        /* The driver's link detector acknowledges 0x20 (DVI) while
         * searching. 0x08 is its separate HDMI-detected event. A PC
         * timing is HDMI too, unless its socket is set to DVI. */
        c->detect_pending = stable != 0;
        sx7_put(s->registers, SX7A_RX_LINK, 1, sx7a_receiver_write(s, SX7A_RX_LINK, SX7A_RX_HDMI | SX7A_RX_DVI));
        format_edge(s);
        sx7_put(s->registers, SX7A_RX_INFO, 1, sx7a_receiver_write(s, SX7A_RX_INFO, SX7A_RX_AVI));
        sx7_put(s->video, SX7A_RX_READ, 4, 0);
        sx7_put(s->video, SX7A_RX_CLOCK, 4, measured);
    }
    /* 5 V, valid input and PHY clock/data recovery are read-only. */
    unsigned old = sx7_get(s->registers, SX7A_RX_STATUS, 1);
    unsigned status = (old & ~0x70u) | (powered ? 0x10 : 0) | (stable ? 0x60 : 0);
    if (old != status) {
        sx7_put(s->registers, SX7A_RX_STATUS, 1, status);
    }
    sx7a_audio_sync(s, channel, changed);
    hdcp_tick(s, measured, now);
    if (sx7a_edge(&c->rx, now)) {
        sx7a_capture_edge(s, c->rx.last);
        changed = true;
    }
    if (changed) {
        sx7a_report_edges(s->video, SX7A_RX_EDGES, &c->rx);
    }
}

#endif
