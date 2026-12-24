/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unencrypted 8-bit HDMI test generator and reference sampler.
 *
 * Render the active raster at the selected input resolution. This
 * plane is independent of the two 1080p graphics planes. Nothing here
 * decides whether the receiver, firmware or panel accepts a signal.
 * It represents the decoded source before panel scaling and processing.
 * An optional moving target is drawn over the static bars and removed
 * by restoring the untouched bar line beneath it.
 */
#ifndef LUMO_PATTERN_H
#define LUMO_PATTERN_H

#include "lumo-source.h"

#define SX7A_PATTERN_MIB 34u
#define SX7A_PATTERN_OFFSET 4096u
#define SX7A_PATTERN_WIDTH 4096u
#define SX7A_PATTERN_HEIGHT 2160u

typedef struct {
    int y, cb, cr;
} SX7YC;

/* ITU-R BT.601 and BT.709, gamma encoded R'G'B' to digital Y'CbCr.
 * Coefficients include the 219/255 luma and 224/255 chroma excursions
 * and 14-bit fixed-point scale. Keep chroma signed relative to 128. */
static inline SX7YC sx7a_encode_yc(uint32_t rgb, bool hd)
{
    int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    int y = hd ? 2991*r + 10064*g + 1016*b : 4207*r + 8260*g + 1604*b;
    int cb = hd ? -1649*r - 5547*g + 7196*b : -2428*r - 4768*g + 7196*b;
    int cr = hd ? 7196*r - 6536*g - 660*b : 7196*r - 6026*g - 1170*b;
    return (SX7YC){16 + ((y + 8192) >> 14), (cb + 8192) >> 14, (cr + 8192) >> 14};
}

static inline uint32_t sx7a_component(int value)
{
    value = (value + 8192) >> 14;
    return value < 0 ? 0 : value > 255 ? 255 : value;
}

static inline uint32_t sx7a_decode_yc(int y, int cb, int cr, bool hd)
{
    int luma = (y - 16) * 19077;
    uint32_t r = sx7a_component(luma + (hd ? 29372 : 26149) * cr);
    uint32_t g = sx7a_component(luma - (hd ? 3494 : 6419) * cb - (hd ? 8731 : 13320) * cr);
    uint32_t b = sx7a_component(luma + (hd ? 34610 : 33050) * cb);
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

/* CTA RGB with default quantization uses the limited excursion, apart
 * from VGA. PC timings use the full range. */
static inline unsigned sx7a_limited_rgb(unsigned value)
{
    unsigned level = (value * 219 + 127) / 255;
    return (level * 255 + 109) / 219;
}

/* The test source uses a box filter for shared chroma samples. This
 * reference decoder replicates a shared sample across its group. Neither
 * filter characterizes the silicon's scaler or picture adjustments. */
static void sx7a_sample_rows(uint32_t *a, uint32_t *b, unsigned width, uint32_t word)
{
    unsigned color = SX7A_COLOR(word);
    unsigned code = word & 255;
    bool hd = SX7A_MODE(word)->height > 576;
    if (color == 0) {
        if (code > 1 && code < 128) {
            for (unsigned i = 0; i < width; ++i) {
                uint32_t rgb = a[i];
                a[i] = 0xff000000u | (sx7a_limited_rgb((rgb >> 16) & 255) << 16) |
                       (sx7a_limited_rgb((rgb >> 8) & 255) << 8) | sx7a_limited_rgb(rgb & 255);
            }
        }
        return;
    }
    if (color == 2) {
        for (unsigned i = 0; i < width; ++i) {
            SX7YC y = sx7a_encode_yc(a[i], hd);
            a[i] = sx7a_decode_yc(y.y, y.cb, y.cr, hd);
        }
        return;
    }
    for (unsigned i = 0; i < width; i += 2) {
        SX7YC x = sx7a_encode_yc(a[i], hd);
        SX7YC y = sx7a_encode_yc(a[i + 1], hd);
        int cb = x.cb + y.cb, cr = x.cr + y.cr;
        if (color == 3) {
            SX7YC z = sx7a_encode_yc(b[i], hd);
            SX7YC w = sx7a_encode_yc(b[i + 1], hd);
            cb = (cb + z.cb + w.cb + 2) >> 2;
            cr = (cr + z.cr + w.cr + 2) >> 2;
            b[i] = sx7a_decode_yc(z.y, cb, cr, hd);
            b[i + 1] = sx7a_decode_yc(w.y, cb, cr, hd);
        } else {
            cb = (cb + 1) >> 1;
            cr = (cr + 1) >> 1;
        }
        a[i] = sx7a_decode_yc(x.y, cb, cr, hd);
        a[i + 1] = sx7a_decode_yc(y.y, cb, cr, hd);
    }
}

/* One-pixel registration marks, 75% bars, a neutral ramp and two
 * resolution wedges. The last two rows of patches distinguish loss
 * of horizontal chroma from loss of both horizontal and vertical chroma.
 * Encode the row kind and phase separately so identical lines only need
 * a copy, even for a native 4096-pixel source. */
static unsigned sx7a_pattern_line(unsigned y, unsigned h)
{
    unsigned edge = y < h / 2 ? y : h - 1 - y;
    if (!edge || edge == h / 20) {
        return 0;
    }
    if (edge < h / 20 || y == h / 2 || y == h * 5 / 8 || y == h * 3 / 4 || y == h * 7 / 8) {
        return 1;
    }
    if (y < h / 2) {
        return 2;
    }
    if (y < h * 5 / 8) {
        return 3;
    }
    if (y < h * 3 / 4) {
        return 4 + (y & 15);
    }
    return y < h * 7 / 8 ? 20 : 21 + (y & 15);
}

static void sx7a_pattern_row(uint32_t *out, unsigned w, unsigned line, bool hd)
{
    static const uint32_t bars[] = {
        0xbfbfbf, 0xbfbf00, 0x00bfbf, 0x00bf00, 0xbf00bf, 0xbf0000, 0x0000bf, 0
    };
    unsigned margin = w / 20;
    unsigned inside = w - 2 * margin;
    for (unsigned x = 0; x < w; ++x) {
        unsigned edge = x < w / 2 ? x : w - 1 - x;
        unsigned col = 0;
        if (!line || !edge || edge == margin) {
            col = 0xffffff;
        } else if (edge > margin && line > 1) {
            unsigned i = x - margin;
            unsigned zone = i * 8 / inside;
            if (line == 2) {
                col = bars[zone];
            } else if (line == 3) {
                col = 0x010101 * (i * 256 / inside);
            } else if (line < 20) {
                unsigned coord = zone < 4 ? x : line - 4;
                col = (coord >> (3 - (zone & 3))) & 1 ? 0xffffff : 0;
            } else {
                unsigned coord = line == 20 ? x : line - 21;
                bool odd = (coord >> (3 - (zone & 3))) & 1;
                /* Match luma to the red or blue patch to within one
                 * code level so loss of chroma is immediately visible. */
                if (zone < 4) {
                    col = odd ? 0xff0000 : hd ? 0x004c00 : 0x008000;
                } else {
                    col = odd ? 0x0000ff : hd ? 0x001a00 : 0x003100;
                }
            }
        }
        out[x] = 0xff000000u | col;
    }
}

/* SD pixel repetition expands the transmitted line, not the logical
 * raster. The static image weaves both fields without interpolation. */
static inline unsigned sx7a_active_width(const SX7Timing *m)
{
    return m->width == 1440 && (m->flags & 1) ? 720 : m->width;
}

static bool sx7a_pattern(uint32_t *out, size_t capacity, unsigned port, uint32_t word)
{
    if (!sx7a_source_valid(port, word)) {
        return false;
    }
    const SX7Timing *m = SX7A_MODE(word);
    unsigned w = sx7a_active_width(m), h = m->height;
    unsigned lines = SX7A_COLOR(word) == 3 ? 2 : 1;
    if (!w || !h || w > SX7A_PATTERN_WIDTH || h > SX7A_PATTERN_HEIGHT ||
        w % 2 || h % lines || capacity < (size_t)w * h) {
        return false;
    }
    uint32_t *last[37] = {0};
    unsigned pairs[37] = {0};
    for (unsigned y = 0; y < h; y += lines) {
        unsigned kind = sx7a_pattern_line(y, h);
        unsigned pair = lines == 2 ? sx7a_pattern_line(y + 1, h) : 0;
        uint32_t *row = out + y * w;
        if (last[kind] && pairs[kind] == pair) {
            memcpy(row, last[kind], lines * w * sizeof(*out));
            continue;
        }
        sx7a_pattern_row(row, w, kind, h > 576);
        if (lines == 2) {
            sx7a_pattern_row(row + w, w, pair, h > 576);
        }
        sx7a_sample_rows(row, row + w, w, word);
        last[kind] = row;
        pairs[kind] = pair;
    }
    return true;
}

/* Optional motion target in the bars. One crossing takes 120 pictures.
 * The number of black ticks identifies the socket, even when both
 * receivers use identical signals. Align the target to chroma pairs.
 * The monochrome endpoints are the same under every reference sampler.
 * Restore only the previous square from an identical, untouched line. */
static unsigned sx7a_target_x(unsigned width, unsigned size, uint64_t picture)
{
    unsigned step = (picture - 1) % 240;
    if (step > 120) {
        step = 240 - step;
    }
    return (width / 8 + step * (width - width / 4 - size) / 120) & ~1u;
}

static void sx7a_move_target(uint32_t *out, unsigned port, uint32_t word,
                             uint64_t previous, uint64_t picture)
{
    const SX7Timing *m = SX7A_MODE(word);
    unsigned w = sx7a_active_width(m), unit = (m->height / 128) & ~1u;
    unsigned size = unit * 16, top = (m->height / 4) & ~1u;
    unsigned old = previous ? sx7a_target_x(w, size, previous) : 0;
    unsigned left = picture ? sx7a_target_x(w, size, picture) : 0;
    const uint32_t *bars = out + (m->height / 8) * w;
    for (unsigned y = 0; y < size; ++y) {
        uint32_t *line = out + (top + y) * w;
        if (previous) {
            memcpy(line + old, bars + old, size * sizeof(*out));
        }
        if (picture) {
            for (unsigned x = 0; x < size; ++x) {
                unsigned i = x / unit, j = y / unit;
                bool rim = !i || i == 15 || !j || j == 15;
                bool tick = j >= 5 && j < 11 && i >= 7 - port && i <= 7 + port &&
                            (i + port) % 2;
                line[left + x] = rim || tick ? 0xff000000 : 0xffffffff;
            }
        }
    }
}

#endif
