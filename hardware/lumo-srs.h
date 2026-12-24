/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An approximation of Volume Leveling and Surround Sound, applied to the
 * host's copy of the speaker sound only.
 *
 * On the TV both are SRS programs that the firmware loads into the audio
 * processor: TruVolume and TheaterSound HD4. They are scrambled, so what
 * they compute is not known. The effects here are the emulator's own.
 *
 * From the stock firmware: where the programs sit in the route, their
 * switches, and the meaning and scale of the levels that it writes. A stock
 * guest showed that Volume Leveling sets SRS_LEVEL_ON and that Surround
 * Sound clears SRS_BYPASS and changes levels. Everything else is assumed:
 *
 * - Leveling steers the loudness slowly to about SRS_TARGET. The firmware's
 *   largest gain times its output gain limits how far quiet sound is raised.
 * - Surround raises the difference of the two channels above the bass,
 *   dialog clarity the middle of their sum, definition the treble, and
 *   TruBass the bass. A level of full scale adds the filtered part once.
 *
 * hardware/lumo-sound.h calls srs_setup before each run of frames and then
 * srs_apply for every frame, ahead of the tone control as on the TV. A
 * setting takes effect at once. */
#ifndef LUMO_SRS_H
#define LUMO_SRS_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "lumo-route.h"

/* Audio processor registers. A 24-bit value has its low byte in the
 * register 0x100 above. */
#define SRS_LEVEL_ON   0xe107u /* bit 0 */
#define SRS_LEVEL_OUT  0xe00au /* 24 bits, 0x10000 is one */
#define SRS_LEVEL_MOST 0xe00du /* likewise */
#define SRS_ENABLE     0xe205u /* SRS_BYPASS and one bit per effect */
#define SRS_BYPASS     0x8000u
#define SRS_TARGET     3277.0  /* 20 dB below full scale, root mean square */
#define SRS_SILENCE    33.0    /* leveling waits below this */

enum { SRS_CLARITY, SRS_SIDE, SRS_DEFINITION, SRS_BASS, SRS_EFFECTS };

typedef struct {
    uint32_t rate;                  /* of the frames, in Hz */
    bool leveling, surround;
    double most;                    /* largest gain of leveling */
    double power, gain;             /* leveling: mean square and gain now */
    double level[SRS_EFFECTS];      /* 0 to 1 */
    double below[SRS_EFFECTS][2];   /* one-pole low passes, see srs_apply */
} SX7Srs;

static inline void srs_setup(SX7Srs *s, const uint16_t *processor, unsigned route, uint32_t rate)
{
    static const struct { uint16_t level, enable; } effects[SRS_EFFECTS] = {
        [SRS_CLARITY] = {0xe209, 0x100}, [SRS_SIDE] = {0xe20d, 0},
        [SRS_DEFINITION] = {0xe20e, 0x800}, [SRS_BASS] = {0xe210, 0x200},
    };
    bool leveling = processor[SRS_LEVEL_ON] & 1 && rou_passes(processor, route, ROU_LEVELING);
    bool surround = !(processor[SRS_ENABLE] & SRS_BYPASS) && rou_passes(processor, route, ROU_SURROUND);
    if (leveling && !s->leveling) {
        s->gain = 1;
        s->power = SRS_TARGET * SRS_TARGET;
    }
    if (surround && !s->surround) {
        memset(s->below, 0, sizeof(s->below));
    }
    s->rate = rate;
    s->leveling = leveling;
    s->surround = surround;
    s->most = 1;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned at = i ? SRS_LEVEL_MOST : SRS_LEVEL_OUT;
        s->most *= (processor[at] << 8 | (processor[at + 0x100] & 255)) / 65536.0;
    }
    for (unsigned i = 0; i < SRS_EFFECTS; ++i) {
        bool on = !effects[i].enable || processor[SRS_ENABLE] & effects[i].enable;
        s->level[i] = on ? processor[effects[i].level] / 32767.0 : 0;
    }
}

/* Move a value towards another with this time constant in seconds. */
static inline double srs_follow(const SX7Srs *s, double *value, double to, double seconds)
{
    *value += (to - *value) / (seconds * s->rate + 1);
    return *value;
}

/* The part of a signal below this frequency. */
static inline double srs_low(SX7Srs *s, unsigned effect, unsigned k, double x, double hertz)
{
    return srs_follow(s, &s->below[effect][k], x, 1 / (2 * 3.14159265358979 * hertz));
}

/* One frame, left and right. Louder than full scale is clipped. */
static inline void srs_apply(SX7Srs *s, int16_t frame[2])
{
    if (!s->leveling && !s->surround) {
        return;
    }
    double v[2] = {frame[0], frame[1]};
    if (s->leveling) {
        double power = (v[0] * v[0] + v[1] * v[1]) / 2;
        srs_follow(s, &s->power, power, power > s->power ? 0.1 : 0.4);
        if (s->power > SRS_SILENCE * SRS_SILENCE) {
            double want = SRS_TARGET / sqrt(s->power);
            want = want < s->most ? want : s->most;
            srs_follow(s, &s->gain, want, want < s->gain ? 0.05 : 1);
        }
        v[0] *= s->gain;
        v[1] *= s->gain;
    }
    if (s->surround) {
        double middle = (v[0] + v[1]) / 2, side = (v[0] - v[1]) / 2;
        double speech = middle - srs_low(s, SRS_CLARITY, 0, middle, 1000);
        speech = srs_low(s, SRS_CLARITY, 1, speech, 4000);
        middle += s->level[SRS_CLARITY] * speech;
        side += s->level[SRS_SIDE] * (side - srs_low(s, SRS_SIDE, 0, side, 200));
        for (unsigned k = 0; k < 2; ++k) {
            double x = k ? middle - side : middle + side;
            v[k] = x + s->level[SRS_BASS] * srs_low(s, SRS_BASS, k, x, 150) +
                   s->level[SRS_DEFINITION] * (x - srs_low(s, SRS_DEFINITION, k, x, 5000));
        }
    }
    for (unsigned k = 0; k < 2; ++k) {
        frame[k] = v[k] > 32767 ? 32767 : v[k] < -32768 ? -32768 : (int16_t)lrint(v[k]);
    }
}

#endif
