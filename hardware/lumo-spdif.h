/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the M60-D1 sends from its optical S/PDIF socket and through the audio
 * return channel of HDMI 1, for the host only.
 *
 * The audio processor connects one of several transmitters to the socket.
 * The stock software uses two of them for sound that the models produce:
 *
 *   3  the processor's own, for PCM. It gets the samples of the AV core
 *      output that SPD_ROUTE leads to, through a volume control of its own.
 *      The stock software takes output 1, as it does for the speakers.
 *   6  the AV core's output 4, stream 3 in hardware/lumo-audio.h. The AV
 *      firmware fills it with AC-3, E-AC-3 and DTS in IEC 61937 bursts.
 *   4, 7 and 11  the HDMI input's compressed sound, unchanged.
 *
 * spd_play gets each run of frames that these outputs read. What the socket
 * sends goes into a ring at SPD_RING in the sx7video file, two 16-bit words
 * per frame as in hardware/lumo-sound.h, and PCM has its volume and the
 * delay line of hardware/lumo-delay.h applied. The firmware delays bursts
 * itself, by whole frames of compressed sound, before it writes them.
 * spd_play also follows the bursts of output 4 while the socket sends PCM.
 * hardware/lumo-coded.h names the bursts from HDMI with spd_link and offers
 * each of their frames to spd_pass.
 * spd_report publishes the state of both transmitters. sim/optical.py reads
 * this page. The cable is known to sim/sx7a_cables.py alone, because the TV
 * sends with or without a receiver. The guest sees none of the page.
 *
 * The return channel carries the same signal. The display processor opens it
 * with SPD_GATE, and spd_report adds that as SPD_RETURN to the state.
 *
 * Register numbers and their use come from the stock AV firmware and the
 * TV's platform library, the preambles from IEC 61937-1. What the numbers 3
 * and 6 stand for is inferred from the names of the stock sound paths that
 * set them. That the return channel carries the socket's signal is inferred
 * too: the AV firmware's handler for it is empty. Assumptions: the mute
 * register silences both, the socket is dark while the mute register holds a
 * one, PCM leaves at the rate of its output, and the enable bit covers the
 * processor's own transmitter alone. PCM after another transmitter starts with
 * a silent delay line, because a line with a clock of its own would have run
 * empty by then. Not modeled: PCM from
 * HDMI through transmitters 4, 7 and 11, and a second decoder (stream 2) that
 * some paths mix in, where a
 * mixer adds several outputs. */
#ifndef LUMO_SPDIF_H
#define LUMO_SPDIF_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "lumo-sound.h"

#define SPD_PAGE 0xf000u
#define SPD_RING 0x10000u /* SND_FRAMES frames */
enum {                    /* words at SPD_PAGE, the first two as at SND_PAGE */
    SPD_RATE,             /* Hz */
    SPD_COUNT,            /* frames sent, modulo 2^32, stored last */
    SPD_GAINS,            /* two signed 16-bit gains in quarter decibels, left first */
    SPD_STATE,            /* the transmitter, 0 for a dark socket, and the flags below */
    SPD_PATH,             /* processor registers SPD_SELECT and SPD_ROUTE */
    SPD_FORM,             /* processor registers SPD_CONTROL and SPD_CATEGORY */
    SPD_STATUS,           /* AV core register SPD_CSBITS */
    SPD_PCM,              /* rate of the output that PCM comes from, 0 while it stands still */
    SPD_CORE,             /* the same for output 4 */
    SPD_BURSTS,           /* bursts that began in output 4 */
    SPD_BURST,            /* Pc and Pd of the last one, or 0 */
    SPD_PERIOD,           /* frames from one burst to the next, or 0 */
    SPD_PEAKS,            /* largest PCM magnitudes before the delay, two 16-bit values */
    SPD_HDMI,             /* frame rate of compressed sound from HDMI, or 0 */
    SPD_HDMI_BURST,       /* its Pc and Pd, or 0 */
    SPD_DELAY,            /* PCM frames written ahead of the count */
};
#define SPD_PRESENT 0x10u /* the AV core runs */
#define SPD_MUTED   0x20u /* by the mute register */
#define SPD_RETURN  0x40u /* the return channel is open */

/* Audio processor registers. The transmitter is in bits 11:8 of the first.
 * A route names one source per channel, left on top. Bit 7 of the control
 * word enables the transmitter and bit 6 permits copies. A gain is as in
 * hardware/lumo-sound.h. The category has channel status bit 8 on top. */
#define SPD_SELECT    0x0003u
#define SPD_ROUTE     0x000du
#define SPD_VOLUME(k) (0x0059u + (k))
#define SPD_CONTROL   0x800cu
#define SPD_CATEGORY  0x800du
enum { SPD_OWN = 3, SPD_AV = 6 };

#define SPD_MUTE   0x1500ee14u /* 16 bits, written by the ARM side */
#define SPD_CSBITS 0x11002078u /* channel status of output 4, bit 0 on top */

#define SPD_GATE   0x19c000a7u /* bit 0 opens the return channel */

#define SPD_LOST   8192u       /* longer than the period of any burst in use */
#define SPD_WINDOW 4096u       /* frames that one peak covers */

typedef struct {
    const uint8_t *ram;        /* the first 256 MiB of guest RAM */
    uint8_t *page;             /* sx7video, or NULL */
    const uint16_t *processor; /* registers of the audio processor */
    uint32_t since;            /* frames since the last preamble, at most SPD_LOST */
    uint32_t period, burst;    /* as published */
    uint32_t bursts;
    bool preamble;             /* the next frame holds Pc and Pd */
    uint32_t window;           /* PCM frames in loud */
    uint16_t loud[2], peak[2]; /* the window that runs, and the last whole one */
    uint32_t link, link_burst; /* SPD_HDMI and SPD_HDMI_BURST */
    SX7Delay delay;            /* as applied to PCM since the socket last sent something else */
} SX7Spdif;

/* The transmitter whose frames leave the socket, or 0 for none. */
static inline unsigned spd_sender(const SX7Spdif *s, uint8_t *bus)
{
    unsigned select = s->processor[SPD_SELECT] >> 8 & 15;
    bool off = select == SPD_OWN && !(s->processor[SPD_CONTROL] & 0x80);
    return off || (sx7_get(bus, SPD_MUTE, 2) & 1) ? 0 : select;
}

/* Find the bursts in one more frame of output 4. A burst starts with the
 * words Pa and Pb in one frame, and Pc and Pd in the next. */
static inline void spd_follow(SX7Spdif *s, uint16_t left, uint16_t right)
{
    if (s->preamble) {
        s->preamble = false;
        s->burst = left | (uint32_t)right << 16;
        ++s->bursts;
    } else if (left == 0xf872 && right == 0x4e1f) {
        s->preamble = true;
        s->period = s->burst ? s->since : 0;
        s->since = 0;
    }
    if (s->since < SPD_LOST && ++s->since == SPD_LOST) {
        s->burst = s->period = 0;
    }
}

/* One PCM sample at the level that leaves the socket. */
static inline uint16_t spd_level(SX7Spdif *s, unsigned k, uint16_t sample, double gain)
{
    long value = lround((int16_t)sample * gain);
    value = value < -32768 ? -32768 : value > 32767 ? 32767 : value;
    uint16_t size = labs(value);
    s->loud[k] = size > s->loud[k] ? size : s->loud[k];
    return value;
}

/* Take the frames that an output reads, which belong to this transmitter. */
static inline void spd_play(SX7Spdif *s, uint8_t *bus, unsigned sender, const SX7AudioRun *r)
{
    bool pcm = sender == SPD_OWN;
    if (!s->page || !snd_valid(r)) {
        return;
    }
    bool sent = spd_sender(s, bus) == sender;
    if (pcm != sent) { /* bursts, or a dark socket: PCM starts afresh later */
        s->delay = (SX7Delay){0};
    }
    if (pcm && !sent) {
        return;
    }
    double gain[2];
    for (unsigned k = 0; k < 2; ++k) {
        gain[k] = pow(10, ((int16_t)s->processor[SPD_VOLUME(k)] >> 6) / 80.0);
    }
    /* PCM counts from the top of a sample. The firmware's burst driver puts
     * each 16-bit word in the low half of four bytes. */
    unsigned half = pcm ? r->bytes - 2 : 0;
    uint32_t *head = (uint32_t *)(s->page + SPD_PAGE), count = head[SPD_COUNT];
    uint8_t *ring = s->page + SPD_RING;
    uint32_t ahead = !pcm ? 0 : dly_ahead(&s->delay, dly_samples(bus, s->processor, SPD_ROUTE),
                                          r->rate, ring, SND_FRAMES, count);
    for (uint32_t i = 0; i < r->frames; ++i) {
        uint16_t word[2];
        for (unsigned k = 0; k < 2; ++k) {
            unsigned sample = i * r->channels + (k && r->channels > 1);
            word[k] = snd_half(s->ram, r, sample * r->bytes + half);
            word[k] = pcm ? spd_level(s, k, word[k], gain[k]) : word[k];
        }
        if (!pcm) {
            spd_follow(s, word[0], word[1]);
        } else if (++s->window == SPD_WINDOW) {
            for (unsigned k = 0; k < 2; ++k) {
                s->peak[k] = s->loud[k];
                s->loud[k] = 0;
            }
            s->window = 0;
        }
        if (sent) {
            uint8_t *out = ring + 4 * ((count++ + ahead) % SND_FRAMES);
            for (unsigned k = 0; k < 2; ++k) {
                out[2 * k] = word[k];
                out[2 * k + 1] = word[k] >> 8;
            }
        }
    }
    if (sent) {
        __atomic_store_n(head + SPD_DELAY, ahead, __ATOMIC_RELAXED);
        __atomic_store_n(head + SPD_RATE, r->rate, __ATOMIC_RELAXED);
        __atomic_store_n(head + SPD_COUNT, count, __ATOMIC_RELEASE);
    }
}

/* Name the compressed sound that the HDMI input receives, zeros for none. */
static inline void spd_link(SX7Spdif *s, uint32_t rate, uint32_t burst)
{
    s->link = rate;
    s->link_burst = burst;
}

/* Send one of its frames if a transmitter for it is selected. */
static inline void spd_pass(SX7Spdif *s, uint8_t *bus, uint16_t left, uint16_t right)
{
    unsigned sender = s->page ? spd_sender(s, bus) : 0;
    if (sender != 4 && sender != 7 && sender != 11) {
        return;
    }
    s->delay = (SX7Delay){0}; /* PCM starts afresh later, as in spd_play */
    uint32_t *head = (uint32_t *)(s->page + SPD_PAGE), count = head[SPD_COUNT];
    uint8_t *out = s->page + SPD_RING + 4 * (count % SND_FRAMES);
    out[0] = left;
    out[1] = left >> 8;
    out[2] = right;
    out[3] = right >> 8;
    __atomic_store_n(head + SPD_DELAY, 0, __ATOMIC_RELAXED);
    __atomic_store_n(head + SPD_RATE, s->link, __ATOMIC_RELAXED);
    __atomic_store_n(head + SPD_COUNT, count + 1, __ATOMIC_RELEASE);
}

/* Publish everything but the frames. pcm and core are the rates at which
 * outputs 1 and 4 read their rings, or 0. */
static inline void spd_report(SX7Spdif *s, uint8_t *bus, uint32_t pcm, uint32_t core)
{
    if (!s->page) {
        return;
    }
    const uint16_t *processor = s->processor;
    unsigned sender = spd_sender(s, bus);
    if (!core) {
        s->since = s->period = s->burst = 0;
        s->preamble = false;
    }
    if (!pcm || sender != SPD_OWN) {
        s->window = 0;
        s->loud[0] = s->loud[1] = s->peak[0] = s->peak[1] = 0;
    }
    uint32_t gains[2];
    for (unsigned k = 0; k < 2; ++k) {
        gains[k] = (uint16_t)((int16_t)processor[SPD_VOLUME(k)] >> 6);
    }
    const uint32_t words[] = {
        [SPD_GAINS] = gains[0] | gains[1] << 16,
        [SPD_STATE] = sender | SPD_PRESENT | (sx7_get(bus, SPD_MUTE, 2) & 1 ? SPD_MUTED : 0) |
                      (sx7_get(bus, SPD_GATE, 1) & 1 ? SPD_RETURN : 0),
        [SPD_PATH] = processor[SPD_SELECT] | (uint32_t)processor[SPD_ROUTE] << 16,
        [SPD_FORM] = processor[SPD_CONTROL] | (uint32_t)processor[SPD_CATEGORY] << 16,
        [SPD_STATUS] = sx7_get(bus, SPD_CSBITS, 4),
        [SPD_PCM] = pcm,
        [SPD_CORE] = core,
        [SPD_BURSTS] = s->bursts,
        [SPD_BURST] = s->burst,
        [SPD_PERIOD] = s->period,
        [SPD_PEAKS] = s->peak[0] | (uint32_t)s->peak[1] << 16,
        [SPD_HDMI] = s->link,
        [SPD_HDMI_BURST] = s->link_burst,
    };
    for (unsigned i = SPD_GAINS; i < sizeof(words) / sizeof(*words); ++i) {
        __atomic_store_n((uint32_t *)(s->page + SPD_PAGE) + i, words[i], __ATOMIC_RELAXED);
    }
}

#endif
