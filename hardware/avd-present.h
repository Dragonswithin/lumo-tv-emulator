/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The way of a decoded frame from guest memory to the host window: which
 * frame lies at an address, and the picture file that shows it.
 *
 * Every decoder in the process (hardware/avd-engine.c) reports the frames
 * that it writes to picture_keep(). The scan-out engine knows only
 * addresses, so picture_find() supplies the shape of the frame there. A new
 * frame removes all older ones that it overwrites, whichever decoder wrote
 * them. A frame stays known after its stream has ended, as its pixels do.
 *
 * The decoder process is the only writer of the picture file and
 * sim/decoder.py reads it. The file never enters guest memory. Its first
 * page holds four words: a sequence number, width, height and the buffer
 * in use. The two 32-bit BGRX buffers alternate. The sequence is odd while
 * a buffer is written, so a reader's copy is good if the sequence moved on
 * by at most two meanwhile. A width of zero means nothing to show.
 *
 * Conversion assumes 8-bit limited range, BT.709 above 576 lines and
 * BT.601 below, with chroma repeated. Interlaced video goes through
 * hardware/avd-fields.h, one picture per field. The TV's own scaler and
 * picture settings are not modeled.
 *
 * One fault of the TV is shown on purpose. picture_torn() decides when, and
 * picture_tear() scrambles the converted picture. Guest memory stays as it
 * is, and so does the frame that later frames refer to. */
#ifndef AVD_PRESENT_H
#define AVD_PRESENT_H

#include "avd-fields.h"
#include "avd-frames.h"

#define PICTURE_MIB    69u
#define PICTURE_OFFSET 0x100000u
#define PICTURE_BYTES  0x2200000u /* 34 MiB, room for 4096 x 2160 */
#define PICTURE_WIDTH  4096u
#define PICTURE_HEIGHT 2160u
enum { PICTURE_SEQUENCE, PICTURE_COLUMNS, PICTURE_ROWS, PICTURE_BUFFER };

static inline uint8_t picture_clip(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

static inline void picture_row(uint8_t *restrict out, const uint8_t *restrict luma,
                               const uint8_t *restrict chroma, unsigned width, bool hd)
{
    const int red = hd ? 1836 : 1634, blue = hd ? 2163 : 2066;
    const int green_cb = hd ? 218 : 401, green_cr = hd ? 546 : 832;
    for (unsigned x = 0; x < width; x++) {
        int y = 1192 * (luma[x] - 16) + 512;
        int cb = chroma[x & ~1u] - 128, cr = chroma[x | 1u] - 128;
        out[4 * x] = picture_clip((y + blue * cb) >> 10);
        out[4 * x + 1] = picture_clip((y - green_cb * cb - green_cr * cr) >> 10);
        out[4 * x + 2] = picture_clip((y + red * cr) >> 10);
        out[4 * x + 3] = 255;
    }
}

#define PICTURE_KEPT 256u
static struct picture_source picture_kept[PICTURE_KEPT];

static inline bool picture_touch(const struct picture_source *a, const struct picture_source *b)
{
    const uint8_t *const a_planes[] = {a->luma, a->chroma}, *const b_planes[] = {b->luma, b->chroma};
    size_t a_bytes = (size_t)a->pitch * a->rows, b_bytes = (size_t)b->pitch * b->rows;
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned k = 0; k < 2; k++) {
            if (a_planes[i] < b_planes[k] + (b_bytes >> k) && b_planes[k] < a_planes[i] + (a_bytes >> i)) {
                return true;
            }
        }
    }
    return false;
}

/* Remember a frame that was just written. */
static inline void picture_keep(const struct picture_source *s)
{
    static unsigned oldest;
    struct picture_source *place = NULL;
    for (unsigned i = 0; i < PICTURE_KEPT; i++) {
        struct picture_source *old = &picture_kept[i];
        if (old->luma && picture_touch(old, s)) {
            old->luma = NULL;
        }
        if (!place && !old->luma) {
            place = old;
        }
    }
    if (!place) {
        place = &picture_kept[oldest++ % PICTURE_KEPT];
    }
    *place = *s;
}

/* Describe what is on screen when the scan starts at this byte of a luma
 * plane. In a plane of rows, the firmware crops both sides of a picture by
 * moving the address along the first row. */
static inline bool picture_find(const uint8_t *at, struct picture_source *s)
{
    for (unsigned i = 0; i < PICTURE_KEPT; i++) {
        *s = picture_kept[i];
        if (!s->luma || at < s->luma || at >= s->luma + (size_t)s->pitch * s->rows) {
            continue;
        }
        size_t offset = at - s->luma, column = s->form == AVD_PACKED ? offset / 5 * 4 : offset;
        if (s->form != AVD_TILES && 2 * column < s->width && !(column & 1)) {
            s->luma += offset;
            s->chroma += offset;
            s->width -= 2 * column;
        }
        return true;
    }
    return false;
}

/* Whether the rows of a frame lie in its planes and fit the picture file. */
static inline bool picture_fits(const struct picture_source *s)
{
    return s->width && s->height && s->width <= PICTURE_WIDTH && s->height <= PICTURE_HEIGHT &&
           s->height <= s->rows && s->width * (s->form == AVD_PACKED ? 5 : 4) / 4 <= s->pitch;
}

/* Whether a frame can be compared with another one line by line. */
static inline bool picture_alike(const struct picture_source *a, const struct picture_source *b)
{
    return a->form == b->form && a->width == b->width && a->height == b->height && picture_fits(a);
}

/* Ten-bit pictures that the panel shows scrambled. This is a measured rule
 * and not a model of a cause, which is unknown. Seen on the panel of the
 * M60-D1 on 2026-12-27 with HEVC in 1920 x 1080: rows of 2560 bytes are
 * scrambled at 60 pictures per second, and clean at 30 and while the clock
 * stands. Rows of 6144 bytes, which the AV firmware's two decoder switches
 * select, are clean at 60. The border between 30 and 60 is not measured, so
 * TORN_NS lies between them. Other row lengths are not measured and count
 * as clean. */
#define TORN_PITCH 2560u
#define TORN_NS    25000000u   /* mean time per picture, 40 per second */
#define TORN_REST  100000000u  /* longest time that counts, and the clock stands */

struct picture_rate {
    const uint8_t *luma; /* the picture on screen */
    uint64_t since, mean; /* when it came, mean time per picture, both in ns */
    bool torn;
};

/* Note what is on screen at a time of the TV's clock. Returns whether the
 * panel shows it scrambled. */
static inline bool picture_torn(struct picture_rate *r, const struct picture_source *s, uint64_t now)
{
    uint64_t gap = now - r->since;
    if (!r->luma || gap >= TORN_REST) {
        r->mean = TORN_REST;
    } else if (r->luma != s->luma) {
        r->mean = (7 * r->mean + gap) / 8;
    }
    if (r->luma != s->luma) {
        r->luma = s->luma;
        r->since = now;
    }
    return r->torn = s->form == AVD_PACKED && s->pitch == TORN_PITCH && r->mean < TORN_NS;
}

/* Whether a scrambled picture has been standing and has to be shown again. */
static inline bool picture_rests(const struct picture_rate *r, uint64_t now)
{
    return r->torn && now - r->since >= TORN_REST;
}

/* The look of the fault: the top eighth is right, a quarter of the height
 * has torn lines, and blocks are displaced below. Only the look is meant,
 * not the exact place of each block. */
static inline void picture_tear(uint8_t *out, unsigned width, unsigned height)
{
    static uint8_t row[4 * PICTURE_WIDTH];
    const unsigned block = 64, blocks = width / block;
    for (unsigned y = height / 8; blocks > 1 && y < height; y++) {
        uint8_t *line = out + (size_t)y * width * 4;
        memcpy(row, line, (size_t)width * 4);
        if (y < height * 3 / 8) {
            size_t shift = (size_t)(1 + y * 37 % (width - 1)) * 4;
            memcpy(line, row + shift, width * 4 - shift);
            memcpy(line + width * 4 - shift, row, shift);
            continue;
        }
        for (unsigned x = 0; x < blocks; x++) {
            unsigned from = (x + 1 + (x ^ y / block) % (blocks - 1)) % blocks;
            memcpy(line + x * block * 4, row + from * block * 4, block * 4);
        }
    }
}

/* Publish a frame, or nothing at all for a NULL source. fields is NULL
 * unless the scan is interlaced. */
static inline void picture_show(uint32_t *file, const struct picture_source *s, const struct fields *fields,
                                bool torn)
{
    unsigned width = s && picture_fits(s) ? s->width : 0, height = width ? s->height : 0;
    uint32_t sequence = __atomic_load_n(file + PICTURE_SEQUENCE, __ATOMIC_RELAXED) & ~1u;
    unsigned buffer = !file[PICTURE_BUFFER];
    __atomic_store_n(file + PICTURE_SEQUENCE, sequence + 1, __ATOMIC_SEQ_CST);
    if (width) {
        uint8_t *out = (uint8_t *)file + PICTURE_OFFSET + buffer * (size_t)PICTURE_BYTES;
        uint8_t luma[PICTURE_WIDTH + 4], chroma[PICTURE_WIDTH + 4];
        for (unsigned y = 0; y < height; y++) {
            if (fields) {
                fields_rows(fields, s, y, luma, chroma);
            } else {
                avd_get_row(s->luma, s->form, s->pitch, y, luma, width);
                if (!(y & 1)) {
                    avd_get_row(s->chroma, s->form, s->pitch, y / 2, chroma, width);
                }
            }
            picture_row(out + (size_t)y * width * 4, luma, chroma, width, height > 576);
        }
        if (torn) {
            picture_tear(out, width, height);
        }
    }
    file[PICTURE_COLUMNS] = width;
    file[PICTURE_ROWS] = height;
    file[PICTURE_BUFFER] = buffer;
    __atomic_store_n(file + PICTURE_SEQUENCE, sequence + 2, __ATOMIC_RELEASE);
}

#endif
