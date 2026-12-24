/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unprotected HDMI 1..4. Optional sound source on the locked input, stereo
 * LPCM or IEC 61937 bursts of AC-3 or E-AC-3 in the frames of such a stream.
 * This part of the display core models the receiver's status, packet RAM
 * and audio clock recovery. Its report in SX7A_AUDIO_REPORT tells the AV
 * core that sound arrives. hardware/lumo-audio-in.h makes the samples. The
 * detector's code for 192 kHz continues its table and is an assumption. The
 * stock driver only checks that the code is not zero.
 * See tests/sx7a_capture.c for timing and readback examples. */
#ifndef LUMO_HDMI_AUDIO_H
#define LUMO_HDMI_AUDIO_H

#define SX7A_RX_AUDIO 8u
#define SX7A_RX_N     0x19c00045u
#define SX7A_RX_CTS   0x19c00048u
#define SX7A_RX_FREQ  0x19c00056u
#define SX7A_RX_FS    0x19c0015fu
#define SX7A_AUDIO_PACKET_READ 1u
#define SX7A_AUDIO_ACR_READ 2u
#define SX7A_AUDIO_FREQ_READ 4u
#define SX7A_AUDIO_FS_READ 8u

/* The source chooses N for the actual TMDS clock. This includes fractional
 * rates and the halved link clock of 4:2:0. The receiver exposes 20 bits
 * each for N and CTS. Use the nearest integer CTS for a stable source. */
static inline uint32_t sx7a_audio_n(uint32_t tmds, unsigned rate)
{
    if (rate == 3) { /* 192 kHz takes four times the N of 48 kHz */
        return 4 * sx7a_audio_n(tmds, 2);
    }
    static const uint16_t values[][3] = {
        {4096, 6272, 6144}, {4576, 7007, 6864}, {11648, 17836, 11648},
        {11648, 8918, 5824}, {5824, 4459, 5824}, {3072, 4704, 5120},
        {5824, 8918, 5824}, {3072, 9408, 6144}
    };
    unsigned row;
    switch ((tmds + 500) / 1000) {
    case 25175: row = 1; break;
    case 74176: row = 2; break;
    case 148352: row = 3; break;
    case 296703: row = 4; break;
    case 297000: row = 5; break;
    case 593407: row = 6; break;
    case 594000: row = 7; break;
    default: row = 0;
    }
    return values[row][rate];
}

static void sx7a_audio_begin(SX7Audio *a, unsigned mode, uint32_t tmds)
{
    static const uint8_t codes[] = {3, 0, 2, 14}; /* IEC 60958 consumer sampling frequency */
    unsigned rate = mode == SX7A_EAC3 ? 3 : mode == SX7A_AC3 ? 2 : (mode - 1) / 3;
    unsigned depth = (mode - 1) % 3;
    a->mode = mode;
    a->rate = sx7a_sound_hz(mode);
    a->frequency = codes[rate];
    a->n = sx7a_audio_n(tmds, rate);
    uint32_t scale = 128u * a->rate;
    a->cts = ((uint64_t)tmds * a->n + scale / 2) / scale;

    /* HDMI Audio InfoFrame, two channels, front left/right. The synthetic
     * generator labels its PCM format explicitly. Payload size excludes
     * the checksum. All other fields and reserved bytes remain zero.
     * Compressed sound leaves its format to the bursts. */
    a->packet[0] = 0x84;
    a->packet[1] = 1;
    a->packet[2] = 10;
    if (mode <= 9) {
        a->packet[4] = 0x11;
        a->packet[5] = ((rate + 1) << 2) | (depth + 1);
    }
    unsigned sum = 0;
    for (unsigned i = 0; i < sizeof(a->packet); ++i) {
        sum += a->packet[i];
    }
    a->packet[3] = (uint8_t)-sum;
}

/* One writer. Keep the observed bytes separate from the host-selected
 * format. Never report a partially read packet as a firmware sample. */
static void sx7a_audio_report(SX7Media *s)
{
    uint32_t at = SX7A_AUDIO_REPORT;
    SX7Audio *a = &s->capture.audio;
    uint32_t tag = sx7_get(s->video, at + 48, 4) + 1;
    if (!tag) {
        tag = 1;
    }
    sx7_put(s->video, at, 4, tag);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sx7_put(s->video, at + 4, 4, a->first_edge ? s->capture.measured : 0);
    sx7_put(s->video, at + 8, 4, a->mode);
    sx7_put(s->video, at + 12, 4, a->n);
    sx7_put(s->video, at + 16, 4, a->cts);
    sx7_put(s->video, at + 20, 4, a->sampled | ((uint32_t)a->frequency << 8));
    sx7_put(s->video, at + 24, 4, a->frames);
    sx7_put(s->video, at + 28, 4, a->frames >> 32);
    if (a->sampled & SX7A_AUDIO_PACKET_READ) {
        memcpy(s->video + at + 32, a->packet, sizeof(a->packet));
    } else {
        memset(s->video + at + 32, 0, sizeof(a->packet));
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sx7_put(s->video, at + 48, 4, tag);
}

static void sx7a_audio_sampled(SX7Media *s, unsigned mask)
{
    SX7Audio *a = &s->capture.audio;
    if (!(a->sampled & mask)) {
        a->sampled |= mask;
        sx7a_audio_report(s);
    }
}

static uint8_t sx7a_audio_packet(SX7Media *s, unsigned index)
{
    SX7Audio *a = &s->capture.audio;
    if (!a->mode || !a->first_edge || index >= sizeof(a->packet)) {
        return 0;
    }
    if (!(a->sampled & SX7A_AUDIO_PACKET_READ)) {
        a->next = !index ? 1 : index == a->next ? index + 1 : 0;
        if (a->next == sizeof(a->packet)) {
            sx7a_audio_sampled(s, SX7A_AUDIO_PACKET_READ);
        }
    }
    return a->packet[index];
}

static uint8_t sx7a_audio_register(SX7Media *s, unsigned reg)
{
    SX7Audio *a = &s->capture.audio;
    if (!a->first_edge) {
        return reg == SX7A_RX_FREQ ? 1 : 0; /* No indicated rate. */
    }
    if (reg == SX7A_RX_FS) {
        /* Independent of IEC channel status. The 488 driver's detected
         * sample rate table uses 1, 2 and 3 in bits 6:4 for these rates.
         * Zero takes the audio reset branch at display offset 1a8988. */
        sx7a_audio_sampled(s, SX7A_AUDIO_FS_READ);
        return (a->mode == SX7A_EAC3 ? 7 : a->mode == SX7A_AC3 ? 3 : 1u + (a->mode - 1) / 3) << 4;
    }
    if (reg == SX7A_RX_FREQ) {
        sx7a_audio_sampled(s, SX7A_AUDIO_FREQ_READ);
        return a->frequency;
    }
    unsigned i = reg - SX7A_RX_N;
    if (!(a->sampled & SX7A_AUDIO_ACR_READ)) {
        a->acr_next = !i ? 1 : i == a->acr_next ? i + 1 : 0;
        if (a->acr_next == 6) {
            sx7a_audio_sampled(s, SX7A_AUDIO_ACR_READ);
        }
    }
    return (reg < SX7A_RX_CTS ? a->n : a->cts) >> (8 * (i % 3));
}

/* A format change does not tear down video lock. No audio event is
 * generated until a fresh vertical edge. Loss of DDC, HPD, video or the
 * advertised format retires the previous stream and all its observations. */
static void sx7a_audio_sync(SX7Media *s, unsigned channel, bool changed)
{
    SX7Capture *c = &s->capture;
    SX7Audio *a = &c->audio;
    uint32_t mode = 0;
    if (c->measured && c->rx.port < 4 && channel < 4 && c->format != SX7A_FORMAT_DVI) {
        uint32_t selected = sx7_get(s->video, SX7A_AUDIO_MODE(c->rx.port), 4);
        mode = sx7a_sound_mode(selected, sx7_get(s->video, SX7A_RX_STEREO(channel), 4));
    }
    if (mode == a->mode && (!changed || !mode)) {
        return;
    }
    *a = (SX7Audio){0};
    unsigned info = sx7_get(s->registers, SX7A_RX_INFO, 1);
    sx7_put(s->registers, SX7A_RX_INFO, 1, info & ~SX7A_RX_AUDIO);
    if (mode) {
        sx7a_audio_begin(a, mode, sx7a_link_hz(c->rx.stable, c->format));
    }
    sx7a_audio_report(s);
}

static void sx7a_audio_edge(SX7Media *s)
{
    SX7Capture *c = &s->capture;
    SX7Audio *a = &c->audio;
    if (!a->first_edge) {
        a->first_edge = c->rx.edges;
    }
    /* Count stereo sample times since the first packet. Count elapsed
     * periods even when a late timer coalesced several vertical events. */
    uint64_t periods = c->rx.edges - a->first_edge;
    __uint128_t pixels = (__uint128_t)periods * sx7a_period(SX7A_MODE(c->rx.stable));
    a->frames = (pixels * a->rate) / sx7a_pixel_hz(c->rx.stable);
    sx7a_audio_report(s);
}
#endif
