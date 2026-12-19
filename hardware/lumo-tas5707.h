/* SPDX-License-Identifier: GPL-2.0-or-later */
/* TI TAS5707 control port for the 488 board. SLOS556B, pp. 25-27,
 * Table 4 and Table 18. The I2C address byte is 0x36 for writes, 0x37
 * for reads. The audio stream and signal processing are not simulated. */
#ifndef LUMO_TAS5707_H
#define LUMO_TAS5707_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define TAS_LAST 0x50u
#define TAS_BIQUAD_BYTES 20u
#define TAS_TRIM_NS INT64_C(50000000)
#define TAS_CONTROL 0x6520u /* Atomic host snapshot following the optional light device. */
#define TAS_CONFIG  0x6524u /* Serial format, master fine steps and slew setting. */

typedef struct {
    uint8_t regs[TAS_LAST + 1][TAS_BIQUAD_BYTES];
    uint8_t pending[TAS_BIQUAD_BYTES];
    unsigned offset;
    int64_t trim_at;
    uint32_t trims, mute_writes, volume_writes, biquads, partial, unsupported;
} TAS5707;

/* Two channel controls. Follow the TAS5707 shutdown bit and the soft
 * mute masks in sound/soc/codecs/tas571x.h. The inverted 8-bit master
 * and channel controls use ff for mute. These are requested gates only.
 * Do not infer an attached serial clock, a PCM route or acoustic output. */
static uint32_t tas5707_control(const TAS5707 *t)
{
    uint32_t master = t->regs[7][0], ch1 = t->regs[8][0], ch2 = t->regs[9][0];
    unsigned mute = t->regs[6][0] & 3;
    bool shutdown = (t->regs[5][0] & 0x40) != 0;
    unsigned blocked = shutdown || master == 0xff ? 3 :
                       mute | (ch1 == 0xff ? 1 : 0) | (ch2 == 0xff ? 2 : 0);
    return 0x80000000u | master | ch1 << 8 | ch2 << 16 | mute << 24 |
           (uint32_t)shutdown << 26 | (uint32_t)!!t->trim_at << 27 | blocked << 28 |
           (uint32_t)!!(t->regs[0x1b][0] & 0x40) << 30;
}

static void tas5707_tick(TAS5707 *t, int64_t now)
{
    if (t->trim_at && now >= t->trim_at) {
        t->regs[0x1b][0] |= 0x40;
        t->trim_at = 0;
    }
}

static unsigned tas5707_width(unsigned sub)
{
    if (sub <= 0x0a || sub == 0x0e || (sub >= 0x10 && sub <= 0x14) ||
        (sub >= 0x1a && sub <= 0x1c)) {
        return 1;
    }
    if (sub == 0x20 || sub == 0x25 || (sub >= 0x40 && sub <= 0x42) ||
        sub == 0x46 || sub == 0x50) {
        return 4;
    }
    if (sub >= 0x29 && sub <= 0x36) {
        return TAS_BIQUAD_BYTES;
    }
    if (sub >= 0x3a && sub <= 0x3c) {
        return 8;
    }
    return 0;
}

static void tas5707_init(TAS5707 *t)
{
    static const uint8_t initial[] = {
        0x6c, 0x70, 0, 0xa0, 0x05, 0x40, 0, 0xff, 0x30, 0x30, 0, 0, 0, 0, 0x91, 0,
        0x02, 0xac, 0x54, 0xac, 0x54, 0, 0, 0, 0, 0, 0x0f, 0x82, 0x02
    };
    static const struct { uint8_t sub, bytes[4]; } words[] = {
        { 0x20, { 0x00, 0x01, 0x77, 0x72 } }, { 0x25, { 0x01, 0x02, 0x13, 0x45 } },
        { 0x40, { 0xfd, 0xa2, 0x14, 0x90 } }, { 0x41, { 0x03, 0x84, 0x21, 0x09 } },
        { 0x42, { 0x00, 0x08, 0x42, 0x10 } }, { 0x50, { 0x0f, 0x70, 0x80, 0x00 } }
    };
    memset(t, 0, sizeof(*t));
    for (unsigned i = 0; i < sizeof(initial); ++i) {
        t->regs[i][0] = initial[i];
    }
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        memcpy(t->regs[words[i].sub], words[i].bytes, 4);
    }
    for (unsigned i = 0x29; i <= 0x3c; ++i) {
        if (tas5707_width(i)) {
            t->regs[i][1] = 0x80;
        }
    }
}

static void tas5707_commit(TAS5707 *t, unsigned sub, int64_t now)
{
    uint8_t value = t->pending[0];
    switch (sub) {
    case 0x01: /* Identification */
        return;
    case 0x02: /* Write zero to clear sticky errors. */
        t->regs[sub][0] &= value;
        return;
    case 0x06:
        t->mute_writes++;
        break;
    case 0x07: case 0x08: case 0x09: case 0x0a:
        /* SLOS556B table 13. Writes without D7 leave the previous
         * fine setting intact, including during a multi-byte transfer. */
        if (sub == 0x0a && !(value & 0x80)) {
            return;
        }
        t->volume_writes++;
        break;
    case 0x1b:
        /* Use the documented minimum wait as the simulated trim latency. */
        if (value == 0) {
            t->trim_at = now + TAS_TRIM_NS;
            t->trims++;
            t->regs[sub][0] = 0x80;
        }
        return;
    default:
        t->biquads += tas5707_width(sub) == TAS_BIQUAD_BYTES;
    }
    memcpy(t->regs[sub], t->pending, tas5707_width(sub));
}

/* A register can straddle FIFO transfers. Only a complete register
 * commits. A new START or STOP discards the trailing partial register. */
static bool tas5707_access(TAS5707 *t, unsigned *sub, bool read, uint8_t *data,
                           unsigned size, int64_t now)
{
    tas5707_tick(t, now);
    for (unsigned i = 0; i < size; ++i) {
        unsigned width = tas5707_width(*sub);
        if (t->offset >= width) {
            t->unsupported++;
            return false;
        }
        if (read) {
            data[i] = t->regs[*sub][t->offset];
        } else {
            t->pending[t->offset] = data[i];
        }
        if (++t->offset == width) {
            if (!read) {
                tas5707_commit(t, *sub, now);
            }
            t->offset = 0;
            ++*sub;
        }
    }
    return true;
}

#endif
