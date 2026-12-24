/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The audio processor's tone control: the TV's five-band equalizer, or bass
 * and treble, applied to the host's copy of the speaker sound only.
 *
 * hardware/lumo-sound.h calls ton_setup before each run of frames and then
 * ton_apply for every sample. ton_setup follows the routes from the speakers
 * back to the AV core, as sim/sound_path.py does, and turns the filters off
 * when the tone control is not in the way. A new setting takes effect at
 * once and keeps the filters' memory, so it does not click.
 *
 * Registers, limits and modes come from the stock firmware. The TV's own
 * equalizer page names its bands, 100 Hz to 10 kHz, and a stock guest showed
 * which register each one sets and that a step on that page is four units.
 * Assumptions: a unit is an eighth of a decibel, which makes the firmware's
 * limits -12 and +15 dB, the sixth and seventh band stay at zero as the
 * stock page leaves them, and the shape of the filters. Bands are peaking
 * filters about as wide as their distance, bass and treble are shelves at
 * the outer two frequencies. */
#ifndef LUMO_TONE_H
#define LUMO_TONE_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define TON_BANDS 5u
#define TON_MODE  0x8066u   /* bit 0: bands, not bass and treble */
#define TON_BASS  0x0063u   /* bass on top, treble below */
#define TON_BAND  0x0064u   /* two bands per register, the lower on top */
#define TON_Q     0.9

typedef struct {
    double b0, b1, b2, a1, a2;
    double x[2][2], y[2][2]; /* per channel, the last value first */
} SX7Biquad;

typedef struct {
    uint32_t rate;           /* that the filters are made for */
    bool graphic, active;
    int8_t gain[TON_BANDS];  /* units */
    SX7Biquad band[TON_BANDS];
} SX7Tone;

/* Does the sound of this route register pass the tone control? */
static inline bool ton_routed(const uint16_t *processor, unsigned route)
{
    static const struct { uint8_t first, outputs, shift; uint16_t input; } stages[] = {
        {0x2e, 8, 8, 0x0036},                       /* delay line 0 */
        {0x62, 2, 0, 0x8052},                       /* trims of the speakers */
        {0x98, 2, 8, 0x0090}, {0x9a, 2, 8, 0x0096}, /* parametric equalizers */
    };
    unsigned source = processor[route] >> 8;
    for (unsigned step = 0; step < 8 && source - 0x72 >= 2; ++step) {
        unsigned i = 0;
        while (i < 4 && source - stages[i].first >= stages[i].outputs) {
            ++i;
        }
        if (i == 4) {
            return false;
        }
        source = processor[stages[i].input] >> stages[i].shift & 255;
    }
    return source - 0x72 < 2;
}

/* A peaking filter, or a shelf below (-1) or above (1) the frequency. The
 * formulas are those of Robert Bristow-Johnson's equalizer cookbook. */
static inline void ton_design(SX7Biquad *f, double hertz, double rate, double decibels, int shelf)
{
    double a = pow(10, decibels / 40), w = 2 * 3.14159265358979 * hertz / rate;
    double c = cos(w), alpha = sin(w) / (2 * (shelf ? sqrt(0.5) : TON_Q)), n;
    if (!shelf) {
        n = 1 + alpha / a;
        f->b0 = (1 + alpha * a) / n;
        f->b2 = (1 - alpha * a) / n;
        f->b1 = f->a1 = -2 * c / n;
        f->a2 = (1 - alpha / a) / n;
        return;
    }
    double s = shelf, r = 2 * sqrt(a) * alpha;
    n = a + 1 - s * (a - 1) * c + r;
    f->b0 = a * (a + 1 + s * (a - 1) * c + r) / n;
    f->b1 = -2 * s * a * (a - 1 + s * (a + 1) * c) / n;
    f->b2 = a * (a + 1 + s * (a - 1) * c - r) / n;
    f->a1 = 2 * s * (a - 1 - s * (a + 1) * c) / n;
    f->a2 = (a + 1 - s * (a - 1) * c - r) / n;
}

static inline void ton_setup(SX7Tone *t, const uint16_t *processor, unsigned route, uint32_t rate)
{
    static const double hertz[TON_BANDS] = {100, 300, 1000, 3000, 10000};
    int8_t gain[TON_BANDS] = {0};
    bool graphic = processor[TON_MODE] & 1;
    if (ton_routed(processor, route)) {
        for (unsigned i = 0; graphic && i < TON_BANDS; ++i) {
            gain[i] = processor[TON_BAND + i / 2] >> (i & 1 ? 0 : 8);
        }
        if (!graphic) {
            gain[0] = processor[TON_BASS] >> 8;
            gain[TON_BANDS - 1] = processor[TON_BASS];
        }
    }
    uint32_t drift = rate > t->rate ? rate - t->rate : t->rate - rate;
    if (drift <= t->rate / 100 && graphic == t->graphic && !memcmp(gain, t->gain, sizeof(gain))) {
        return; /* the firmware trims its sample clocks */
    }
    bool was = t->active;
    t->active = false;
    for (unsigned i = 0; i < TON_BANDS; ++i) {
        double top = 0.45 * rate;
        ton_design(&t->band[i], hertz[i] < top ? hertz[i] : top, rate, gain[i] / 8.0,
                   graphic ? 0 : !i ? -1 : i == TON_BANDS - 1 ? 1 : 0);
        if (!was) {
            memset(t->band[i].x, 0, sizeof(t->band[i].x));
            memset(t->band[i].y, 0, sizeof(t->band[i].y));
        }
        t->active |= gain[i] != 0;
    }
    t->rate = rate;
    t->graphic = graphic;
    memcpy(t->gain, gain, sizeof(gain));
}

/* One sample of channel k. Louder than full scale is clipped. */
static inline int16_t ton_apply(SX7Tone *t, unsigned k, int16_t sample)
{
    if (!t->active) {
        return sample;
    }
    double v = sample;
    for (unsigned i = 0; i < TON_BANDS; ++i) {
        SX7Biquad *f = &t->band[i];
        double y = f->b0 * v + f->b1 * f->x[k][0] + f->b2 * f->x[k][1] - f->a1 * f->y[k][0] - f->a2 * f->y[k][1];
        f->x[k][1] = f->x[k][0];
        f->x[k][0] = v;
        f->y[k][1] = f->y[k][0];
        f->y[k][0] = v = fabs(y) < 1e-9 ? 0 : y; /* no denormal numbers in silence */
    }
    return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)lrint(v);
}

#endif
