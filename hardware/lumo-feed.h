/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Decoded video at the SX7A display processor's capture input.
 *
 * The capture block takes its picture from HDMI or from the main scan-out
 * channel in lumo-mpegdisp.h. Both raise the same vertical events, and the
 * stock firmware measures the source and sets up its panel frame lock from
 * them. Without the events its lock limits stay zero, and one of its
 * interrupt handlers then loops forever on a second picture.
 *
 * sx7a_feed_tick is called on the display core under the device lock with
 * virtual nanoseconds. It returns true for each new field and reports the
 * latest boundary in `last`. A late poll merges the fields that passed and
 * keeps the phase. The period comes from the raster registers that the AV
 * core programs in the shared register file. That core keeps its own field
 * clock, so the two agree in rate and not in phase.
 *
 * The meaning of the route field is inferred: the stock firmware leaves 1
 * there for decoded video and 7 for HDMI 1. This file only times the
 * fields. The receiver (lumo-receiver.h) posts them, the display processor
 * (lumo-panel.h) measures how long they last, and no pixels pass through
 * here. */
#ifndef LUMO_FEED_H
#define LUMO_FEED_H

#include "lumo-mpegdisp.h"

#define SX7A_CAP_ROUTE   0x19900404u /* source in bits 18:16 */
#define SX7A_CAP_DECODER 1u

typedef struct {
    int64_t last, next; /* next is zero while no decoded video arrives */
} SX7Feed;

static inline bool sx7a_feed_selected(uint8_t *bus)
{
    return ((sx7_get(bus, SX7A_CAP_ROUTE, 4) >> 16) & 7) == SX7A_CAP_DECODER;
}

static inline bool sx7a_feed_tick(SX7Feed *feed, uint8_t *bus, int64_t now)
{
    int64_t period = sx7a_feed_selected(bus) ? mpd_period(bus, 0) : 0;
    if (!period || !feed->next) {
        feed->next = period ? now + period : 0;
        return false;
    }
    if (now < feed->next) {
        return false;
    }
    feed->last = now - (now - feed->next) % period;
    feed->next = feed->last + period;
    return true;
}

#endif
