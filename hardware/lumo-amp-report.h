/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Amplifier observations shared by the ARM I2C master and the bench.
 * Only counters and controls, no samples or filter coefficients. */
#ifndef LUMO_AMP_REPORT_H
#define LUMO_AMP_REPORT_H

static void amp_report(const SX7Amp *a, uint8_t *video)
{
    sx7_put(video, 20, 4, a->writes);
    sx7_put(video, 24, 4, a->reads);
    sx7_put(video, 28, 4, a->stops);
    sx7_put(video, 32, 4, a->rejected);
#ifdef LUMO_SX7A_488
    const TAS5707 *t = &a->tas;
    sx7_put(video, 40, 4, t->trims);
    sx7_put(video, 44, 4, t->mute_writes);
    sx7_put(video, 48, 4, t->volume_writes);
    sx7_put(video, 52, 4, t->biquads);
    sx7_put(video, 56, 4, t->partial);
    sx7_put(video, 60, 4, t->unsupported);
    if (a->initialized) {
        uint32_t config = 0x80000000u | t->regs[4][0] |
                          (t->regs[0x0a][0] & 3u) << 8 |
                          (t->regs[0x0e][0] & 7u) << 16;
        sx7_put(video, TAS_CONFIG, 4, config);
        sx7_put(video, TAS_CONTROL, 4, tas5707_control(t));
    }
#endif
}

#endif
