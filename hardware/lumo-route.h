/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Which stages of the audio processor the sound of an output passes.
 *
 * The firmware connects the stages by writing the number of a source into
 * the input register of each. rou_passes() follows that back from an
 * output. hardware/lumo-tone.h and hardware/lumo-srs.h ask it whether they
 * apply. sim/sound_path.py does the same for the board monitor.
 *
 * Numbers and registers come from the stock firmware's module table. Those
 * of the two SRS programs belong to the slots that the settings file for
 * speaker type A1 loads them into, 7 and 4. A mixer adds up three pairs of
 * inputs, whose gains are not looked at. Only the left channel is followed. */
#ifndef LUMO_ROUTE_H
#define LUMO_ROUTE_H

#include <stdbool.h>
#include <stdint.h>

/* First output of a stage as a source, which also names the stage. */
#define ROU_TONE     0x72u
#define ROU_LEVELING 0xacu           /* SRS TruVolume */
#define ROU_SURROUND 0xa6u           /* SRS TheaterSound HD4 */

static const struct {
    uint8_t first, outputs, shift, pairs;
    uint16_t input;
} rou_stages[] = {
    {0x2e, 8, 8, 1, 0x0036},                          /* delay line 0 */
    {0xae, 2, 8, 1, 0x004d},                          /* delay line 1 */
    {0x62, 2, 0, 1, 0x8052}, {0x69, 2, 0, 1, 0x8059}, /* trims */
    {0x98, 2, 8, 1, 0x0090}, {0x9a, 2, 8, 1, 0x0096}, /* parametric equalizers */
    {ROU_TONE, 2, 0, 1, 0x8062},
    {0x5a, 6, 8, 1, 0x0168},                          /* voice */
    {0x7a, 2, 0, 3, 0x8071}, {0x7c, 2, 0, 3, 0x8100}, /* mixers */
    {0x86, 6, 8, 1, 0x007c}, {0x80, 6, 8, 1, 0x0077}, /* surround, its decoder */
    {ROU_SURROUND, 6, 8, 1, 0x010c}, {ROU_LEVELING, 2, 8, 1, 0x010f},
};

/* Does this source lead back to the stage? Seen has a bit for each stage
 * on the way so far, which ends a loop. */
static inline bool rou_leads(const uint16_t *processor, unsigned source, unsigned stage, uint32_t seen)
{
    for (unsigned i = 0; i < sizeof(rou_stages) / sizeof(*rou_stages); ++i) {
        if (source - rou_stages[i].first >= rou_stages[i].outputs) {
            continue;
        }
        if (rou_stages[i].first == stage) {
            return true;
        }
        for (unsigned k = 0; k < rou_stages[i].pairs && !(seen & 1u << i); ++k) {
            unsigned next = processor[rou_stages[i].input + 2 * k] >> rou_stages[i].shift & 255;
            if (rou_leads(processor, next, stage, seen | 1u << i)) {
                return true;
            }
        }
        return false;
    }
    return false;
}

/* Does the output with this route register get its sound through the stage? */
static inline bool rou_passes(const uint16_t *processor, unsigned route, unsigned stage)
{
    return rou_leads(processor, processor[route] >> 8, stage, 0);
}

#endif
