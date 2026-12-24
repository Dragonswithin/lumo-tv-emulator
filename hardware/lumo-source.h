/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unencrypted HDMI timing generator. A contact, a clock, a receiver
 * sampling it and the TV accepting a mode are separate observations.
 * Input selection is one host-owned word per HDMI socket. */
#ifndef LUMO_SOURCE_H
#define LUMO_SOURCE_H

#include "lumo-connectors.h"

typedef struct {
    uint32_t khz;
    uint16_t width, height, hf, hs, hb, vf, vs, vb;
    uint8_t flags;
} SX7Timing;

static const SX7Timing sx7a_timings[256] = {
#define SX7A_TIMING(code, ...) [code] = {__VA_ARGS__},
#include "lumo-timings.h"
#undef SX7A_TIMING
};

typedef struct {
    uint32_t requested, stable;
    int64_t acquire;
    unsigned port;
    /* Per lock, measured in virtual device time. One interlaced edge
     * is one field. Late polling can see several periods in one tick. */
    int64_t first, last, next;
    uint64_t edges;
    uint32_t fraction, sampled_edges, posted, cleared;
} SX7Receiver;

static inline int64_t sx7a_receiver_deadline(const SX7Receiver *rx)
{
    return rx->stable ? rx->next : rx->acquire;
}

/* One optional sound stream on the selected HDMI receiver. Its samples are
 * made in lumo-audio-in.h, its compressed bursts in lumo-coded.h. */
typedef struct {
    uint32_t mode, n, cts, rate;
    uint64_t first_edge, frames;
    uint8_t packet[14], frequency, next, acr_next, sampled;
} SX7Audio;

/* The source's copy protection request, see lumo-hdcp.h. */
typedef struct {
    int64_t due;
    uint32_t locked, asked;
    uint8_t kind, port, state, next;
    bool sent;
} SX7Hdcp;

typedef struct {
    SX7Receiver rx;
    SX7Audio audio;
    int64_t drive_at[4];
    uint32_t measured, read_mask;
    uint8_t avi[17], avi_next;
    bool detect_pending;
    uint8_t format, hdr_next; /* lumo-format.h */
    SX7Hdcp hdcp;
} SX7Capture;

#define SX7A_ALT        0x0100u
#define SX7A_SOURCE_ON  0x8000u
#define SX7A_COLOR(w)   (((w) >> 9) & 3u)
#define SX7A_MODE(w)    (&sx7a_timings[(w) & 255u])

/* A sound format is 0 for none, 1 to 9 for stereo PCM with three word sizes
 * per rate, or one of these at 48 kHz. A mask of offered formats has the
 * rate/depth pairs of SX7Edid.stereo and two bits above them. */
enum { SX7A_AC3 = 10, SX7A_EAC3 = 11 };
#define SX7A_OFFER_AC3  (1u << 24)
#define SX7A_OFFER_EAC3 (1u << 25)

static inline uint32_t sx7a_offered(uint32_t stereo, uint32_t channels)
{
    return stereo | (channels >> 4 & 15 ? SX7A_OFFER_AC3 : 0) | (channels >> 8 & 15 ? SX7A_OFFER_EAC3 : 0);
}

/* A generator starts only a format that the TV's EDID offers. */
static inline unsigned sx7a_sound_mode(uint32_t selected, uint32_t mask)
{
    uint32_t bit = selected == SX7A_AC3 ? SX7A_OFFER_AC3 : selected == SX7A_EAC3 ? SX7A_OFFER_EAC3 :
                   selected && selected <= 9 ? 1u << (selected - 1) : 0;
    return mask & bit ? selected : 0;
}

/* Frames per second on the link. E-AC-3 needs four times its sample rate. */
static inline unsigned sx7a_sound_hz(unsigned mode)
{
    static const unsigned rates[] = {32000, 44100, 48000, 48000, 192000};
    return !mode || mode > SX7A_EAC3 ? 0 : rates[mode <= 9 ? (mode - 1) / 3 : mode - 7];
}

/* Source-side HPD filtering, independent of the receiver PLL. Use the
 * 500 ms HDMI connect filter from AMD DC (program_hpd_filter) as the
 * virtual PC's behavior. A cable loss stops the clock immediately. */
#define SX7A_PLUG_NS INT64_C(500000000)
static inline bool sx7a_drive(int64_t *at, bool connected, int64_t now)
{
    if (!connected) {
        *at = 0;
        return false;
    }
    if (!*at) {
        *at = now > INT64_MAX - SX7A_PLUG_NS ? INT64_MAX : now + SX7A_PLUG_NS;
    }
    return now >= *at;
}

/* Unprotected HDMI AVI InfoFrame. PC timings have no CTA video code.
 * The aspect field cannot encode 256:135, so let the VIC specify it.
 * SD interlace transmits each pixel twice. */
static inline void sx7a_avi(SX7Capture *c, uint32_t word)
{
    uint8_t *p = c->avi;
    memset(p, 0, sizeof(c->avi));
    if (!word) {
        return;
    }
    const SX7Timing *m = SX7A_MODE(word);
    unsigned code = word & 255u;
    unsigned color = SX7A_COLOR(word);
    bool narrow = code == 2 || code == 6 || code == 17 || code == 21 ||
                  3 * m->width == 4 * m->height;
    p[0] = 0x82;
    p[1] = 2;
    p[2] = 13;
    p[4] = (color << 5) | 0x10;
    p[5] = (color ? (m->height <= 576 ? 0x40 : 0x80) : 0) |
           (m->width == 4096 ? 0 : narrow ? 0x10 : 0x20) | 8;
    p[7] = code < 128 ? code : 0;
    p[8] = m->width == 1440 && (m->flags & 1);
    unsigned sum = 0;
    for (unsigned i = 0; i < sizeof(c->avi); ++i) {
        sum += p[i];
    }
    p[3] = -sum;
}

static inline bool sx7a_alternate(unsigned code)
{
    switch (code) {
    case 1: case 2: case 3: case 4: case 5: case 6: case 7:
    case 16: case 32: case 34: case 63:
    case 93: case 95: case 97: case 98: case 100: case 102:
        return true;
    default:
        return false;
    }
}

/* The generator is limited to the union of the two factory profiles
 * on each socket, and at HDMI 5 the PC timings that the converter's program
 * knows. Do not infer the sink's capabilities from this. */
static inline bool sx7a_source_valid(unsigned port, uint32_t word)
{
    unsigned code = word & 255u;
    if (port >= 5 || (word & ~0x7ffu) != SX7A_SOURCE_ON || !SX7A_MODE(word)->khz ||
        ((word & SX7A_ALT) && !sx7a_alternate(code))) {
        return false;
    }
    if (port == 4 && (code == 6 || code == 7 || code == 21 || code == 22)) {
        return false;
    }
    if (code == 96 || code == 97 || code == 101 || code == 102) {
        return port == 0 || SX7A_COLOR(word) == 3;
    }
    return SX7A_COLOR(word) != 3;
}

static inline uint32_t sx7a_pixel_hz(uint32_t word)
{
    uint32_t hz = SX7A_MODE(word)->khz * 1000u;
    if (!(word & SX7A_ALT)) {
        return hz;
    }
    if ((word & 255u) == 1) {
        return 25200000;
    }
    if (hz == 27000000) {
        return 27027000;
    }
    return ((uint64_t)hz * 1000 + 500) / 1001;
}

static inline uint32_t sx7a_tmds_hz(uint32_t word)
{
    return sx7a_pixel_hz(word) >> (SX7A_COLOR(word) == 3);
}

static inline unsigned sx7a_columns(const SX7Timing *m)
{
    return m->width + m->hf + m->hs + m->hb;
}

static inline unsigned sx7a_rows(const SX7Timing *m)
{
    unsigned blank = m->vf + m->vs + m->vb;
    return m->height + ((m->flags & 1) ? 2 * blank + 1 : blank);
}

/* Number of transmitted pixel periods between vertical sync pulses.
 * Horizontal totals for all the interlaced modes are even. */
static inline uint32_t sx7a_period(const SX7Timing *m)
{
    return sx7a_columns(m) * sx7a_rows(m) >> (m->flags & 1);
}

/* Until hardware acquisition times are measured, require two successive
 * intervals of stable clock in virtual time. A mode change or loss of
 * input drops sync immediately. No dependency on desktop refresh rate. */
static inline uint32_t sx7a_sample(SX7Receiver *r, unsigned port, uint32_t word, int64_t now)
{
    if (word != r->requested || port != r->port) {
        *r = (SX7Receiver){.port = port, .requested = word};
        if (sx7a_source_valid(port, word)) {
            uint32_t hz = sx7a_pixel_hz(word);
            int64_t wait = (INT64_C(2000000000) * sx7a_period(SX7A_MODE(word)) + hz - 1) / hz;
            r->acquire = now > INT64_MAX - wait ? INT64_MAX : now + wait;
        }
    }
    if (r->acquire && now >= r->acquire) {
        r->stable = word;
        /* Lock occurs on the scheduled boundary, even if the first
         * poll is late. sx7a_edge coalesces elapsed periods and keeps
         * the original phase, on both the receiver and HDMI-5. */
        r->next = r->first = r->acquire;
        r->acquire = 0;
    }
    return r->stable;
}

/* Advance by rational vertical intervals, carrying sub-nanosecond
 * remainders. A delayed media tick latches one event for the latest edge.
 * Basing the next edge on host presentation would quantize 24/50/120 Hz
 * to the window's redraw rate. */
static inline bool sx7a_edge(SX7Receiver *c, int64_t now)
{
    if (!c->stable || now < c->next || (c->edges && c->last == INT64_MAX)) {
        return false;
    }
    uint32_t hz = sx7a_pixel_hz(c->stable);
    uint64_t period = UINT64_C(1000000000) * sx7a_period(SX7A_MODE(c->stable));
    uint64_t delta = now - c->next;
    /* Find the last edge at or before now. Use a wide product when
     * skipping fields, including after a lengthy host pause. */
    uint64_t advance = 0;
    if (delta >= period / hz) {
        __uint128_t limit = ((__uint128_t)delta + 1) * hz - 1 - c->fraction;
        uint64_t skipped = limit / period;
        c->edges += skipped;
        __uint128_t late = (__uint128_t)skipped * period + c->fraction;
        advance = late / hz;
        c->fraction = late % hz;
    }
    ++c->edges;
    ++c->sampled_edges;
    c->last = c->next + (int64_t)advance;
    uint64_t tick = period + c->fraction;
    int64_t step = tick / hz;
    c->fraction = tick % hz;
    c->next = c->last > INT64_MAX - step ? INT64_MAX : c->last + step;
    return true;
}

#endif
