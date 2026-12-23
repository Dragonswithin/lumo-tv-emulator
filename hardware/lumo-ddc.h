/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The stock C52 fills four EDID RAMs and independently drives HPD.
 * Sample its outputs without handling or changing firmware messages. */
#ifndef LUMO_DDC_H
#define LUMO_DDC_H

#include "lumo-link.h"

template <typename RAM>
static void sx7a_ddc_sample(RAM *ram, SX7Link *link, unsigned p0, unsigned p1, bool refresh)
{
    /* 488 receiver 0 is on P1.3, receivers 1..3 on P0.0..2. Check
     * the physical latches even if the display CPU issued no command.
     * XRAM fb04 enables each 256-byte DDC slave independently. */
    unsigned hpd = ((p1 >> 3) & 1) | ((p0 & 7) << 1);
    unsigned enable = ram->get(0xfb04) & 15;
    unsigned old = __atomic_load_n(&link->hdmi, __ATOMIC_RELAXED);
    unsigned valid = (old >> 8) & enable;
    /* Firmware can finish a table after enabling its DDC bank. Retry
     * only incomplete banks at the pin polling interval. Periodically
     * recheck valid ones too in case a live table was replaced. */
    unsigned sample = (enable ^ ((old >> 4) & 15)) | (refresh ? enable : enable & ~valid);
    if (sample) {
        for (unsigned i = 0; i < 4; ++i) {
            unsigned mask = 1u << i;
            if (!(sample & mask)) {
                continue;
            }
            SX7Edid caps = {};
            if (enable & mask) {
                uint8_t bytes[256];
                for (unsigned j = 0; j < sizeof(bytes); ++j) {
                    bytes[j] = ram->get(0xfc00 + 256 * i + j);
                }
                sx7a_edid(&caps, bytes);
            }
            valid = (valid & ~mask) | ((caps.flags & SX7A_EDID_VALID) ? mask : 0);
            sx7a_report_edid(&link->ddc[i], &caps);
        }
    }
    unsigned lines = hpd | (enable << 4) | (valid << 8);
    if (lines != old) {
        __atomic_store_n(&link->hdmi, lines, __ATOMIC_RELEASE);
    }
}
#endif
