/* SPDX-License-Identifier: GPL-2.0-or-later */
/* De-interlacer for decoded video: one full picture for every field that
 * the guest scans out (hardware/lumo-mpegdisp.h).
 *
 * A frame of interlaced video holds two fields on alternate lines, taken at
 * different moments. picture_show() (hardware/avd-present.h) asks
 * fields_rows() for each line. Lines of the present field are shown as they
 * are. A line between them comes from the field before it where nothing
 * moves, and from its two neighbors where something does. Between
 * FIELDS_STILL and FIELDS_STILL + 256 / FIELDS_GAIN levels of change the two
 * are mixed.
 *
 * Film is progressive, so both fields of a frame can fit together.
 * fields_frame() judges every new frame by whether its moving part combs more
 * than its detail explains. After a few frames that fit, such frames are
 * shown whole. Frames of a 3:2 cadence that mix two pictures are treated as
 * video.
 *
 * The TV's display processor does this in hardware, with motion detection
 * and a film detector of its own. The stock firmware gives it the present
 * field and the three before it, and this model uses the same four. The TV's
 * filters and thresholds are not known. All numbers here are choices of this
 * model. It does not follow slanted edges or compensate motion. Pure memory
 * code without guest protocol. Row buffers need three bytes past the width. */
#ifndef AVD_FIELDS_H
#define AVD_FIELDS_H

#include "avd-frames.h"
#include <stdlib.h>

#define FIELDS_STILL  6  /* change in levels that counts as noise */
#define FIELDS_GAIN   16
#define FIELDS_COMB   10 /* a line this far off both neighbors shows combing */
#define FIELDS_MOVED  12
/* Evidence for film. A frame that fits adds two and another one takes one
 * away, so a 3:2 cadence with two mixed frames in five gets there as well. */
#define FIELDS_LOCK   8
#define FIELDS_LIMIT  16

struct fields {
    bool bottom;        /* the field on screen */
    /* Frames of the fields shown one, two and three fields ago, or NULL. The
     * second has the lines of the present field, the others those between. */
    const struct picture_source *past[3];
    /* Kept from field to field. */
    const uint8_t *shown; /* luma of the frame judged last */
    unsigned film;      /* evidence for film, up to FIELDS_LIMIT */
    bool whole;         /* the fields of this frame belong together */
};

/* The chroma row that belongs to a luma row of an interlaced frame. */
static inline unsigned fields_chroma(const struct picture_source *s, unsigned y)
{
    unsigned row = y / 4 * 2 + (y & 1), last = (s->height + 1) / 2 - 1;
    return row < last ? row : last;
}

static inline void fields_get(const struct picture_source *s, unsigned y, uint8_t *row)
{
    avd_get_row(s->luma, s->form, s->pitch, y, row, s->width);
}

/* Whether a sample stands out from the ones above and below it. */
static inline bool fields_comb(int up, int here, int down)
{
    int a = here - up, b = here - down;
    return (a > FIELDS_COMB && b > FIELDS_COMB) || (a < -FIELDS_COMB && b < -FIELDS_COMB);
}

/* Judge a new frame against the one before it, or NULL. Fine detail stands
 * out from its neighbors too, so the lines of the other field are compared
 * with those of the same field, which are twice as far away but of the same
 * moment. Every eighth line is enough. */
static inline void fields_frame(struct fields *f, const struct picture_source *s,
                                const struct picture_source *before)
{
    uint8_t row[5][AVD_PITCH], old[AVD_PITCH];
    unsigned moved = 0, combed = 0, detail = 0;
    f->whole = false;
    if (!before) {
        f->film = 0;
        return;
    }
    for (unsigned y = 3; y + 2 < s->height; y += 8) {
        for (unsigned i = 0; i < 5; i++) {
            fields_get(s, y - 2 + i, row[i]);
        }
        fields_get(before, y, old);
        for (unsigned x = 0; x < s->width; x++) {
            int here = row[2][x];
            bool change = abs(here - old[x]) > FIELDS_MOVED;
            moved += change;
            combed += change & fields_comb(row[1][x], here, row[3][x]);
            detail += change & fields_comb(row[0][x], here, row[4][x]);
        }
    }
    bool fits = combed <= detail + moved / 16;
    if (moved * 1000 > s->width * s->height / 8) {
        f->film = !fits ? f->film - (f->film > 0) : f->film + 2 < FIELDS_LIMIT ? f->film + 2 : FIELDS_LIMIT;
    }
    f->whole = fits && f->film >= FIELDS_LOCK;
}

/* Fill one luma and one chroma row of the picture for the present field. */
static inline void fields_rows(const struct fields *f, const struct picture_source *s, unsigned y,
                               uint8_t *restrict luma, uint8_t *restrict chroma)
{
    unsigned width = s->width;
    if (f->whole || (y & 1) == f->bottom || s->height < 2) {
        fields_get(s, y, luma);
        avd_get_row(s->chroma, s->form, s->pitch, fields_chroma(s, y), chroma, width);
        return;
    }
    unsigned above = y ? y - 1 : 1, below = y + 1 < s->height ? y + 1 : y - 1;
    uint8_t up[AVD_PITCH], down[AVD_PITCH], near[AVD_PITCH];
    fields_get(s, above, up);
    fields_get(s, below, down);
    avd_get_row(s->chroma, s->form, s->pitch, fields_chroma(s, above), near, width);
    if (!f->past[0] || !f->past[1] || !f->past[2]) {
        for (unsigned x = 0; x < width; x++) {
            luma[x] = (up[x] + down[x] + 1) >> 1;
        }
        memcpy(chroma, near, width);
        return;
    }
    uint8_t old_up[AVD_PITCH], old_down[AVD_PITCH], between[AVD_PITCH], old[AVD_PITCH], far[AVD_PITCH];
    uint16_t moving[AVD_PITCH];
    fields_get(f->past[1], above, old_up);
    fields_get(f->past[1], below, old_down);
    fields_get(f->past[0], y, between);
    fields_get(f->past[2], y, old);
    avd_get_row(f->past[0]->chroma, s->form, f->past[0]->pitch, fields_chroma(s, y), far, width);
    for (unsigned x = 0; x < width; x++) {
        int a = abs(up[x] - old_up[x]), b = abs(down[x] - old_down[x]), c = abs(between[x] - old[x]);
        int most = a > b ? a : b;
        most = ((most > c ? most : c) - FIELDS_STILL) * FIELDS_GAIN;
        int share = most < 0 ? 0 : most > 256 ? 256 : most;
        moving[x] = share;
        luma[x] = (between[x] * (256 - share) + ((up[x] + down[x] + 1) >> 1) * share + 128) >> 8;
    }
    for (unsigned x = 0; x < width; x++) {
        int share = moving[x & ~1u];
        chroma[x] = (far[x] * (256 - share) + near[x] * share + 128) >> 8;
    }
}

#endif
