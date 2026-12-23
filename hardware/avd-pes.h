/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Packet layer of the input of the stream decoder (hardware/avd-engine.c)
 * and of the HEVC decoder (hardware/avd-vdsp.h).
 *
 * Video from the transport processor (hardware/lumo-tsp.h) arrives as PES
 * packets, ISO/IEC 13818-1 section 2.4.3.6. pes_strip() takes the headers
 * out of a piece of the input ring and leaves the elementary stream for
 * libavcodec. pes_pass() accounts for one finished picture: how far the
 * firmware's read pointer moves in the ring, headers included, and which
 * time stamp the picture has.
 *
 * A packet starts at 00 00 01 E0 to EF. None of the decoders' formats
 * contains that code, so a new header also ends a packet that was cut
 * short. Bytes outside a packet are dropped, unless the caller starts with
 * left at PES_OPEN. An unfinished header is left to the caller until the
 * rest arrives.
 *
 * A time stamp dates the first picture that starts in its packet. Other
 * pictures have none. Each stream owns one struct, used from the decoder
 * process's single thread. */
#ifndef AVD_PES_H
#define AVD_PES_H

#include <stdbool.h>
#include <stdint.h>

/* Room for the packets of one 64 KiB piece of input. In a full table a
 * packet joins the one before it and loses its time stamp. */
#define PES_MARKS 2048u
#define PES_HEAD 9u
#define PES_OPEN UINT64_MAX
#define PES_UNDATED UINT64_MAX
/* Zero bytes in front of a start code can count toward either picture. */
#define PES_ZEROS 3u

struct pes_mark {
    uint64_t at;      /* where the payload starts in the elementary stream */
    uint64_t time;    /* 90 kHz, 33 bits, or PES_UNDATED */
    uint32_t extra;   /* ring bytes in front of the payload */
};

struct pes {
    bool on;
    uint64_t left;    /* payload bytes to come, PES_OPEN without a length */
    uint64_t made;    /* elementary stream bytes produced so far */
    uint64_t passed;  /* and those of finished pictures */
    uint64_t later;   /* time stamp for the next picture */
    uint32_t dropped; /* ring bytes without payload since the last mark */
    unsigned first, count;
    struct pes_mark marks[PES_MARKS];
};

static void pes_reset(struct pes *p, bool on)
{
    p->on = on;
    p->left = p->made = p->passed = 0;
    p->later = PES_UNDATED;
    p->dropped = p->first = p->count = 0;
}

/* 1 at a packet header, 0 elsewhere, -1 if the end of the data hides which. */
static int pes_code(const uint8_t *data, unsigned size)
{
    static const uint8_t code[] = {0, 0, 1};
    for (unsigned i = 0; i < sizeof(code); i++) {
        if (i == size) {
            return -1;
        }
        if (data[i] != code[i]) {
            return 0;
        }
    }
    return size == sizeof(code) ? -1 : (data[3] & 0xf0) == 0xe0;
}

static void pes_start(struct pes *p, const uint8_t *h)
{
    uint64_t time = PES_UNDATED;
    if (h[7] & 0x80 && h[8] >= 5) {
        time = (uint64_t)(h[9] >> 1 & 7) << 30 | h[10] << 22 | (h[11] >> 1) << 15 | h[12] << 7 | h[13] >> 1;
    }
    if (p->count == PES_MARKS) {
        p->marks[(p->first + p->count - 1) % PES_MARKS].extra += p->dropped;
    } else {
        p->marks[(p->first + p->count++) % PES_MARKS] = (struct pes_mark){p->made, time, p->dropped};
    }
    p->dropped = 0;
}

/* Reduce data to its payload in place. Returns the number of bytes used up
 * and sets *kept to the payload at the front. The caller presents the
 * remaining bytes again, together with newer ones. */
static unsigned pes_strip(struct pes *p, uint8_t *data, unsigned size, unsigned *kept)
{
    unsigned in = 0, out = 0;
    while (in < size) {
        const uint8_t *h = data + in;
        int code = pes_code(h, size - in);
        if (code < 0) {
            break;
        }
        if (code) {
            if (size - in < PES_HEAD || size - in < PES_HEAD + h[8]) {
                break;
            }
            unsigned head = PES_HEAD + h[8], length = 6 + (h[4] << 8 | h[5]);
            p->left = 0;
            if ((h[6] & 0xc0) == 0x80) {
                p->left = length == 6 ? PES_OPEN : length > head ? length - head : 0;
            } else {
                head = 4;
            }
            p->dropped += head;
            in += head;
            if (p->left) {
                pes_start(p, h);
            }
        } else if (p->left) {
            data[out++] = data[in++];
            p->made++;
            p->left -= p->left != PES_OPEN;
        } else {
            in++;
            p->dropped++;
        }
    }
    *kept = out;
    return in;
}

/* Finish the picture that covers the next bytes of the elementary stream.
 * Returns its size in the ring. */
static uint64_t pes_pass(struct pes *p, uint64_t bytes, uint64_t *time)
{
    uint64_t start = p->passed, ring = bytes;
    *time = p->later;
    p->later = PES_UNDATED;
    p->passed += bytes;
    for (; p->count && p->marks[p->first].at < p->passed; p->count--) {
        const struct pes_mark *m = &p->marks[p->first];
        if (m->time != PES_UNDATED) {
            *(m->at <= start + PES_ZEROS ? time : &p->later) = m->time;
        }
        ring += m->extra;
        p->first = (p->first + 1) % PES_MARKS;
    }
    return ring;
}

#endif
