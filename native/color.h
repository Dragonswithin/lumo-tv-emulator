/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Recolor a picture as the panel converter's settings ask.
 *
 * lumo_color() is part of build/bench.so. sim/picture_color.py fills the
 * SX7Colors table and calls it from several threads, each with its own rows.
 * It keeps no state. Pixels are 32-bit RGB as QImage.Format_RGB32 has them.
 * A picture goes through the Color Tuner, one matrix with an offset, and a
 * table per color from 12 to 8 bits. */
#ifndef LUMO_NATIVE_COLOR_H
#define LUMO_NATIVE_COLOR_H

#include <stdint.h>

typedef struct {
    int32_t matrix[9]; /* 8-bit input to 12-bit output, 1024 for 1 */
    int32_t offset[3]; /* the same scale */
    int32_t tuned;     /* whether `tuner` has an effect */
    int32_t tuner[6][3]; /* red, yellow, green, cyan, blue, magenta: hue in 1/256 of the way
                          * to the next, saturation and brightness in 1/256 */
    uint8_t curve[3][4096];
} SX7Colors;

/* Move a color between the six axes around it. Gray has no hue and stays. */
static inline void color_tune(const SX7Colors *t, int32_t *red, int32_t *green, int32_t *blue)
{
    int32_t r = *red, g = *green, b = *blue;
    int32_t high = r > g ? r : g, low = r < g ? r : g;
    high = high > b ? high : b;
    low = low < b ? low : b;
    int32_t chroma = high - low;
    if (!chroma) {
        return;
    }
    int32_t share = 65793 / chroma; /* one division, exact for a pure color */
    int32_t hue = high == r ? ((g - b) * share >> 8) + (g < b ? 1536 : 0)
                : high == g ? ((b - r) * share >> 8) + 512 : ((r - g) * share >> 8) + 1024;
    hue = hue >= 1536 ? hue - 1536 : hue;
    const int32_t *from = t->tuner[hue >> 8], *to = t->tuner[(hue >> 8) == 5 ? 0 : (hue >> 8) + 1];
    int32_t part = hue & 255, change[3];
    for (int i = 0; i < 3; i++) {
        change[i] = (from[i] * (256 - part) + to[i] * part) >> 8;
    }
    if (!(change[0] | change[1] | change[2])) {
        return;
    }
    hue += change[0];
    hue = hue < 0 ? hue + 1536 : hue >= 1536 ? hue - 1536 : hue;
    int32_t up = chroma * (hue & 255) / 256, down = chroma - up, c[3];
    switch (hue >> 8) {
    case 0: c[0] = chroma, c[1] = up, c[2] = 0; break;
    case 1: c[0] = down, c[1] = chroma, c[2] = 0; break;
    case 2: c[0] = 0, c[1] = chroma, c[2] = up; break;
    case 3: c[0] = 0, c[1] = down, c[2] = chroma; break;
    case 4: c[0] = up, c[1] = 0, c[2] = chroma; break;
    default: c[0] = chroma, c[1] = 0, c[2] = down; break;
    }
    int32_t luma = (54 * r + 183 * g + 19 * b) / 256, own = (54 * c[0] + 183 * c[1] + 19 * c[2]) / 256;
    luma += luma * chroma / 256 * change[2] / 256;
    *red = luma + (c[0] - own) * (256 + change[1]) / 256;
    *green = luma + (c[1] - own) * (256 + change[1]) / 256;
    *blue = luma + (c[2] - own) * (256 + change[1]) / 256;
}

static inline uint32_t color_level(int32_t value)
{
    value = (value + 512) >> 10;
    return value < 0 ? 0 : value > 4095 ? 4095 : value;
}

void lumo_color(uint32_t *out, const uint32_t *in, uint32_t count, const SX7Colors *t);

void lumo_color(uint32_t *out, const uint32_t *in, uint32_t count, const SX7Colors *t)
{
    const int32_t *m = t->matrix;
    uint32_t last = 0xff000000u, result = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t pixel = in[i] | 0xff000000u;
        if (i && pixel == last) {
            out[i] = result; /* flat areas are common */
            continue;
        }
        last = pixel;
        int32_t r = pixel >> 16 & 255, g = pixel >> 8 & 255, b = pixel & 255;
        if (t->tuned) {
            color_tune(t, &r, &g, &b);
        }
        result = 0xff000000u |
                 (uint32_t)t->curve[0][color_level(m[0] * r + m[1] * g + m[2] * b + t->offset[0])] << 16 |
                 (uint32_t)t->curve[1][color_level(m[3] * r + m[4] * g + m[5] * b + t->offset[1])] << 8 |
                 t->curve[2][color_level(m[6] * r + m[7] * g + m[8] * b + t->offset[2])];
        out[i] = result;
    }
}

#endif
