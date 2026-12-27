/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The two headers of a VP9 frame, found from behind.
 *
 * The Hantro G2 model (hardware/avd-g2.h) knows where the tiles of a frame
 * start and what the firmware read in the headers in front of them.
 * libavcodec needs the headers themselves. vp9_find() looks backwards for an
 * uncompressed header that ends, together with the compressed header whose
 * length it states, exactly at the tiles. Other data passes that test about
 * once in many thousand frames, so a match with the registers' filter and
 * quantizer settings goes first.
 *
 * vp9_stock_fault() tells which frames the TV's own driver sets up wrongly.
 * They still come out right here, because libavcodec keeps its own state.
 *
 * Pure code over a private copy of the bytes. Only profile 0 counts, which
 * has eight-bit 4:2:0 samples. The syntax is that of the VP9 bitstream
 * specification, section 6.2. */
#ifndef AVD_VP9_H
#define AVD_VP9_H

#include <stdbool.h>
#include <stdint.h>

#define VP9_SYNC    0x498342u
#define VP9_HEADERS (65535u + 128u) /* the longest that both can be */

/* What the registers say. Sizes count blocks of eight pixels. The quantizer
 * depends on the segment when there are segments. */
struct vp9_expected { unsigned columns, rows, level, sharpness, quantizer; };

struct vp9_header {
    unsigned bytes, compressed; /* lengths of the two headers */
    unsigned refresh;           /* reference slots that take the frame */
    unsigned references;        /* reference slots that the frame names */
    unsigned context;           /* the saved probabilities that it starts from */
    bool key, hidden, fits;     /* fits: agrees with the registers */
};

/* What the TV's driver holds after the frames so far. */
struct vp9_history {
    unsigned filled;            /* reference slots with a frame */
    bool third;                 /* the last frame used the saved probabilities 3 */
};

enum vp9_fault { VP9_FINE, VP9_WRONG_CONTEXT, VP9_WRONG_REFERENCE };

struct vp9_bits { const uint8_t *data; unsigned at, end; };

/* Bits past the end read as zero. A header that needs them is too long to
 * end in front of the tiles, whatever they are. */
static inline unsigned vp9_take(struct vp9_bits *b, unsigned count)
{
    unsigned value = 0;
    for (; count; count--, b->at++) {
        value = value << 1 | (b->at < b->end ? b->data[b->at / 8] >> (7 - b->at % 8) & 1 : 0);
    }
    return value;
}

/* Skip values that each have a bit in front to say whether they follow. */
static inline void vp9_optional(struct vp9_bits *b, unsigned values, unsigned count)
{
    while (values--) {
        vp9_take(b, vp9_take(b, 1) ? count : 0);
    }
}

static inline bool vp9_parse(const uint8_t *data, unsigned size, const struct vp9_expected *e, struct vp9_header *h)
{
    struct vp9_bits b = {data, 0, 8 * size};
    if (vp9_take(&b, 5) != 0x10) {
        return false; /* marker, profile 0, not an old frame shown again */
    }
    bool key = !vp9_take(&b, 1), sized = key, intra = key;
    h->hidden = !vp9_take(&b, 1);
    bool resilient = vp9_take(&b, 1);
    h->refresh = 0xff;
    h->references = 0;
    h->key = key;
    if (key) {
        if (vp9_take(&b, 24) != VP9_SYNC) {
            return false;
        }
        vp9_take(&b, 4); /* color space and range */
    } else {
        intra = sized = h->hidden && vp9_take(&b, 1);
        vp9_take(&b, resilient ? 0 : 2);
        if (intra && vp9_take(&b, 24) != VP9_SYNC) {
            return false;
        }
        h->refresh = vp9_take(&b, 8);
        if (!intra) {
            for (unsigned i = 0; i < 3; i++) {
                h->references |= 1u << (vp9_take(&b, 4) >> 1); /* a slot and the sign of its motion */
            }
            /* Any of the three can supply the size. */
            sized = !vp9_take(&b, 1) && !vp9_take(&b, 1) && !vp9_take(&b, 1);
        }
    }
    if (sized && (vp9_take(&b, 16) / 8 + 1 != e->columns || vp9_take(&b, 16) / 8 + 1 != e->rows)) {
        return false;
    }
    vp9_optional(&b, 1, 32); /* display size */
    if (!intra) {
        vp9_take(&b, 1);
        vp9_take(&b, vp9_take(&b, 1) ? 0 : 2); /* interpolation filter */
    }
    h->context = vp9_take(&b, resilient ? 2 : 4) & 3;
    if (resilient || intra) {
        h->context = 0;
    }

    unsigned level = vp9_take(&b, 6), sharpness = vp9_take(&b, 3);
    if (vp9_take(&b, 1) && vp9_take(&b, 1)) {
        vp9_optional(&b, 6, 7);
    }
    unsigned quantizer = vp9_take(&b, 8);
    vp9_optional(&b, 3, 5);
    bool segments = vp9_take(&b, 1);
    if (segments) {
        if (vp9_take(&b, 1)) {
            vp9_optional(&b, 7, 8);
            if (vp9_take(&b, 1)) {
                vp9_optional(&b, 3, 8);
            }
        }
        if (vp9_take(&b, 1)) {
            vp9_take(&b, 1);
            for (unsigned i = 0; i < 8; i++) {
                vp9_optional(&b, 1, 9);
                vp9_optional(&b, 1, 7);
                vp9_optional(&b, 1, 2);
                vp9_optional(&b, 1, 0);
            }
        }
    }
    /* A tile is 4 to 64 blocks of 64 pixels wide. */
    unsigned blocks = (e->columns + 7) / 8, split = 0, most = 0;
    while (64u << split < blocks) {
        split++;
    }
    while (blocks >> (most + 1) >= 4) {
        most++;
    }
    while (split < most && vp9_take(&b, 1)) {
        split++;
    }
    vp9_optional(&b, 1, 1);
    h->compressed = vp9_take(&b, 16);
    if (vp9_take(&b, -b.at & 7) || !h->compressed) {
        return false;
    }
    h->bytes = b.at / 8;
    h->fits = level == e->level && sharpness == e->sharpness && (segments || quantizer == e->quantizer);
    return true;
}

/* The driver in the TV's sound and video processor sets up three of the four
 * saved probabilities at a key frame, and the fourth shares its place with a
 * working copy. It fills only the first three of the eight reference slots
 * then. Both were read in the firmware. On an M60-D1 the first frame after
 * one with the fourth probabilities was not finished in time. That this is
 * the reason is an inference. Call it once for each frame, in order. */
static inline enum vp9_fault vp9_stock_fault(struct vp9_history *past, const struct vp9_header *h)
{
    enum vp9_fault fault = VP9_FINE;
    if (h->key) {
        *past = (struct vp9_history){7, false};
        return fault;
    }
    if (h->references & ~past->filled) {
        fault = VP9_WRONG_REFERENCE;
    } else if (past->third && h->context != 3) {
        fault = VP9_WRONG_CONTEXT;
    }
    past->filled |= h->refresh;
    past->third = h->context == 3;
    return fault;
}

/* Returns the length of both headers in front of the tiles, or zero. have
 * counts the bytes that can be read there. */
static inline unsigned vp9_find(const uint8_t *tiles, unsigned have, const struct vp9_expected *e, struct vp9_header *h)
{
    unsigned found = 0;
    struct vp9_header next;
    *h = (struct vp9_header){0};
    for (unsigned n = 1; n <= have && n <= VP9_HEADERS; n++) {
        if (vp9_parse(tiles - n, n, e, &next) && next.bytes + next.compressed == n && (next.fits || !found)) {
            *h = next;
            found = n;
            if (next.fits) {
                break;
            }
        }
    }
    return found;
}

#endif
