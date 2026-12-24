/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Render a pass, once or once for each of its four samples.
 *
 * sx7_render is the entry point for a pixel job. Nearly every pass has equal
 * samples and goes through lumo-raster.h a single time. If a draw covers
 * samples by itself or leaves some out by its mask, the whole pass is drawn
 * four times, with pass->sample naming the one that counts. The four color
 * and four depth images then stay in SX7Raster.samples until the next such
 * pass, and lumo-writeback.h stores them or their mean.
 *
 * Mesa Lima resolves an image by drawing its four parts, each to one sample,
 * and then writing a plain image. So the hardware must merge the samples on
 * that write. That it takes their mean is inferred from this.
 *
 * SX7Raster.samples is allocated on the thread that renders and kept for the
 * life of the raster. All four rounds share the limits on work. */
#ifndef LUMO_MULTISAMPLE_H
#define LUMO_MULTISAMPLE_H

#include <stdlib.h>

#include "lumo-raster.h"

static bool sx7_samples_differ(const SX7Raster *r)
{
    for (unsigned i = 0; i < r->count && i < SX7_DRAW_LIMIT; ++i) {
        if (r->draws[i].color.multisample || r->draws[i].color.hidden) {
            return true;
        }
    }
    return false;
}

static uint32_t sx7_sample_mean(const uint32_t *image, unsigned distance)
{
    const uint32_t mask = 0x00ff00ff;
    uint32_t rb = 0x00020002, ag = 0x00020002;
    for (unsigned k = 0; k < 4; ++k) {
        rb += image[k * distance] & mask;
        ag += image[k * distance] >> 8 & mask;
    }
    return (rb >> 2 & mask) | (ag >> 2 & mask) << 8;
}

static bool sx7_render(SX7Memory *mem, SX7Pass *pass, SX7Raster *r, const uint32_t pp[static 7])
{
    unsigned budget = SX7_WORK_LIMIT;
    r->general.budget = SX7_GENERAL_LIMIT;
    pass->sample = 0;
    if (!sx7_samples_differ(r)) {
        return sx7_render_sample(mem, pass, r, pp, &budget);
    }
    if (pass->width > TILE_COLS * TILE_WIDTH || pass->height > TILE_ROWS * TILE_WIDTH) {
        return false;
    }
    /* Depth fills whole tiles. */
    unsigned size = ((pass->width + 15) & ~15u) * ((pass->height + 15) & ~15u);
    if (r->sample_room < size) {
        free(r->samples);
        r->samples = malloc(8 * sizeof(uint32_t) * size);
        r->sample_room = r->samples ? size : 0;
        if (!r->samples) {
            return false;
        }
    }
    bool drawn = true;
    for (unsigned k = 0; drawn && k < 4; ++k) {
        pass->sample = k;
        drawn = sx7_render_sample(mem, pass, r, pp, &budget);
        if (drawn) {
            memcpy(r->samples + k * size, r->pixels, 4 * pass->width * pass->height);
            if (pass->depth_pixels) {
                memcpy(r->samples + (4 + k) * size, r->depth, 4 * size);
            }
        }
    }
    pass->sample = 0;
    if (!drawn) {
        pass->pixels = pass->depth_pixels = NULL;
        return false;
    }
    for (unsigned i = 0; i < pass->width * pass->height; ++i) {
        r->pixels[i] = sx7_sample_mean(r->samples + i, size);
    }
    pass->samples = r->samples;
    pass->sample_size = size;
    return true;
}
#endif
