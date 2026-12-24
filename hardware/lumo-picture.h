/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Picture settings that the panel converter of the M60-D1 applies: contrast,
 * brightness, color, tint, white balance, the Color Tuner and gamma.
 * lumo-frcx.h passes each accepted command frame to picture_command() and
 * publishes the result in the host page. sim/picture_color.py reads it and
 * native/color.h changes the viewer's picture. The guest sees none of it.
 *
 * The converter turns a setting into a register value with a straight curve
 * between a few points. The end points below were read from its data. Every
 * field holds the difference from the neutral value, so a zeroed SX7Picture
 * leaves the picture as it is. The units of the 12-bit offsets, the tint
 * and the Color Tuner are interpreted by sim/picture_color.py. */
#ifndef LUMO_PICTURE_H
#define LUMO_PICTURE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Converter commands. The first four carry a window byte and 16 bits. */
#define PICTURE_CONTRAST 0x100au
#define PICTURE_BRIGHTNESS 0x100cu
#define PICTURE_SATURATION 0x100eu
#define PICTURE_TINT 0x1010u
#define PICTURE_WHITE 0x1007u     /* six 16-bit values: gains, then offsets, of red, green, blue */
#define PICTURE_WHITE_ONE 0x102au /* window, 16-bit value, index into those six */
/* 4 bytes: window, signed 16-bit value, index of one setting. Longer: a
 * count in byte 2, then from byte 4 an index and a value of 16 bits each,
 * first the six white balance values, then the Color Tuner's. */
#define PICTURE_TUNER 0x1026u
/* 24-bit base table, gamma choice, 16-bit number of points, a bit per color,
 * the points' offsets for red, green and blue, then their positions. */
#define PICTURE_GAMMA 0x1029u

#define PICTURE_POINTS 12u
#define PICTURE_AXES 6u /* red, green, blue, cyan, magenta, yellow */
#define PICTURE_ONE 2048 /* register value of a gain or contrast of 1 */
#define PICTURE_LONGEST 100u

/* Host page record: a change count, the layout, the words of SX7Picture from
 * `contrast` on, the count again. */
#define PICTURE_V1 0x314c4f43u
#define PICTURE_SETTINGS (14u + 3u * PICTURE_AXES + 4u * PICTURE_POINTS)
#define PICTURE_REPORT (PICTURE_SETTINGS + 3u)

typedef struct {
    uint32_t changes;
    int32_t contrast, saturation, tint; /* 2048, 64 and 256 units for 1, 1 and the end of the scale */
    int32_t brightness[3], gain[3], offset[3];
    int32_t gamma;                      /* tenths above 2.2 */
    int32_t points;
    int32_t tuner[PICTURE_AXES][3];       /* hue, saturation, brightness, -255 to 255 */
    int32_t position[PICTURE_POINTS];     /* 0 to 1023 */
    int32_t lift[3][PICTURE_POINTS];      /* added to the 12-bit output there */
} SX7Picture;

_Static_assert(sizeof(SX7Picture) == 4 * (PICTURE_SETTINGS + 1), "SX7Picture has no gaps");

static inline int32_t picture_word(const uint8_t *p)
{
    return p[0] | p[1] << 8;
}

static inline int32_t picture_signed(const uint8_t *p)
{
    return (int16_t)picture_word(p);
}

/* From the neutral setting to `low` at `first` and to `high` at `last`. */
static inline int32_t picture_curve(int32_t value, int32_t first, int32_t neutral, int32_t last, int32_t low, int32_t high)
{
    if (value <= neutral) {
        value = value < first ? first : value;
        return (neutral - value) * low / (neutral - first);
    }
    value = value > last ? last : value;
    return (value - neutral) * high / (last - neutral);
}

static inline void picture_white(SX7Picture *c, unsigned index, int32_t value)
{
    if (index < 3) {
        c->gain[index] = picture_curve(value, 0, 512, 1023, -PICTURE_ONE, 2047);
    } else if (index < 6) {
        c->offset[index - 3] = picture_curve(value, 0, 512, 1023, -2047, 2047);
    }
}

/* Five settings each for red, green and blue, then three each for cyan,
 * magenta and yellow. The offset and gain among them share the registers of
 * the brightness and the white balance, where the last command wins. */
static inline void picture_tuner(SX7Picture *c, unsigned index, int32_t value, bool alone)
{
    unsigned axis = index < 15 ? index / 5 : 3 + (index - 15) / 3;
    unsigned kind = index < 15 ? index % 5 : (index - 15) % 3;

    if (index >= 24) {
        return;
    }
    if (kind < 3) {
        value *= 4;
        c->tuner[axis][kind] = value > 255 ? 255 : value < -255 ? -255 : value;
    } else if (!alone) {
        return; /* the converter skips these two in a list */
    } else if (kind == 3) {
        c->brightness[axis] = picture_curve(value, -100, 0, 100, -1024, 1024);
    } else {
        c->gain[axis] = picture_curve(value, -100, 0, 100, -PICTURE_ONE, 952);
    }
}

static inline void picture_gamma(SX7Picture *c, const uint8_t *p, unsigned size)
{
    static const int8_t tenths[] = {-4, -2, -1, 0, 2};
    unsigned points = size < 7 ? PICTURE_POINTS + 1 : (unsigned)picture_word(p + 4);

    if (points > PICTURE_POINTS || size != 7 + 8 * points) {
        return; /* the stock software sends 0 or 12 points */
    }
    c->gamma = p[3] < sizeof(tenths) ? tenths[p[3]] : 0;
    c->points = points;
    memset(c->position, 0, sizeof(c->position));
    memset(c->lift, 0, sizeof(c->lift));
    for (unsigned i = 0; i < points; i++) {
        c->position[i] = picture_word(p + 7 + 6 * points + 2 * i) & 1023;
        for (unsigned k = 0; k < 3; k++) {
            /* With many points the converter weakens the two above black. */
            int32_t divisor = points > 8 && i == 1 ? 4 : points > 8 && i == 2 ? 2 : 1;
            c->lift[k][i] = p[6] >> k & 1 ? picture_signed(p + 7 + 2 * (k * points + i)) / divisor : 0;
        }
    }
}

static inline void picture_command(SX7Picture *c, unsigned command, const uint8_t *p, unsigned size)
{
    int32_t value = size == 3 ? picture_word(p + 1) : 0;

    if (command == PICTURE_CONTRAST && size == 3) {
        c->contrast = picture_curve(value, 0, 50, 100, -1408, 1248);
    } else if (command == PICTURE_BRIGHTNESS && size == 3) {
        c->brightness[0] = c->brightness[1] = c->brightness[2] = picture_curve(value, 0, 50, 100, -320, 700);
    } else if (command == PICTURE_SATURATION && size == 3) {
        c->saturation = picture_curve(value, 0, 50, 100, -64, 64);
    } else if (command == PICTURE_TINT && size == 3) {
        c->tint = picture_curve(value, 0, 50, 100, 256, -256);
    } else if (command == PICTURE_WHITE && size == 12) {
        for (unsigned i = 0; i < 6; i++) {
            picture_white(c, i, picture_word(p + 2 * i));
        }
    } else if (command == PICTURE_WHITE_ONE && size == 4) {
        picture_white(c, p[3], picture_word(p + 1));
    } else if (command == PICTURE_TUNER && size == 4) {
        picture_tuner(c, p[3], picture_signed(p + 1), true);
    } else if (command == PICTURE_TUNER && size > 4 && size <= PICTURE_LONGEST) {
        for (unsigned i = 0; i < p[2] && 8 + 4 * i <= size; i++) {
            const uint8_t *entry = p + 4 + 4 * i;
            if (i < 6) {
                picture_white(c, entry[0], picture_word(entry + 2));
            } else {
                picture_tuner(c, entry[0], picture_signed(entry + 2), false);
            }
        }
    } else if (command == PICTURE_GAMMA) {
        picture_gamma(c, p, size);
    } else {
        return;
    }
    c->changes++;
}

/* sx7_get and sx7_put come from the including board. */
static void picture_report(const SX7Picture *c, uint8_t *page, uint32_t at)
{
    uint32_t words[PICTURE_SETTINGS + 1];

    if (sx7_get(page, at, 4) == c->changes) {
        return;
    }
    memcpy(words, c, sizeof(words));
    sx7_put(page, at, 4, c->changes);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sx7_put(page, at + 4, 4, PICTURE_V1);
    for (unsigned i = 1; i <= PICTURE_SETTINGS; i++) {
        sx7_put(page, at + 4 + 4 * i, 4, words[i]);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sx7_put(page, at + 4 * (PICTURE_REPORT - 1), 4, c->changes);
}

#endif
