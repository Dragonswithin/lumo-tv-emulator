/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Fast path for Mali-400 programs whose result depends on nothing but the
 * color that the pixel already has, such as the full-screen correction that a
 * browser draws with framebuffer fetch (GL_ARM_shader_framebuffer_fetch).
 *
 * Such a program is a function from color to color. SX7Recolor remembers its
 * results, blending included, for one draw. lumo-pixel.h still computes every
 * color once, so the picture is the same as without the table. A color that
 * is not in the table runs together with the next three pixels of its row, so
 * a page full of noise takes about as long as without the table.
 * sx7_recolor_match decides from the decoded program and the draw's state,
 * sx7_recolor_begin empties the table, and sx7_recolor_triangle fills the
 * pixels whose middle a triangle covers. lumo-general.h owns the table and
 * draws everything that does not match. */
#ifndef LUMO_RECOLOR_H
#define LUMO_RECOLOR_H

#include "lumo-draw.h"
#include "lumo-pixel.h"

#define SX7_RECOLOR_BITS 14u

typedef struct {
    uint32_t old[1u << SX7_RECOLOR_BITS], color[1u << SX7_RECOLOR_BITS];
} SX7Recolor;

/* What sx7_pixel_run needs for this draw. */
typedef struct {
    SX7Memory *mem;
    const SX7Draw *draw;
    const SX7PixelProgram *program;
    const SX7PixelBundle *bundles;
    SX7PixelInput *input;
    SX7PixelMachine *machine;
    unsigned *budget;
} SX7RecolorProgram;

static bool sx7_recolor_match(const SX7Draw *draw, const SX7PixelProgram *p, const SX7PixelBundle *bundles)
{
    const SX7Color *state = &draw->color;
    if (!p->destination || state->multisample || state->alpha_coverage || state->depth.active ||
        state->depth.written) {
        return false;
    }
    for (unsigned i = 0; i < p->count; ++i) {
        const SX7PixelBundle *b = &bundles[p->first + i];
        /* Operations 20 and 21 of the adders compare neighboring pixels. */
        if ((b->pipes & (1u << PIPE_VARYING | 1u << PIPE_SAMPLER)) ||
            ((b->pipes & 1u << PIPE_TEMP) && b->store.fetch && !b->store.color) ||
            ((b->pipes & 1u << PIPE_VEC_ADD) && (b->vadd.op == 20 || b->vadd.op == 21)) ||
            ((b->pipes & 1u << PIPE_ADD) && (b->sadd.op == 20 || b->sadd.op == 21))) {
            return false;
        }
    }
    return true;
}

static inline unsigned sx7_recolor_slot(uint32_t color)
{
    return color * 0x9e3779b1u >> (32 - SX7_RECOLOR_BITS);
}

/* Color 0 belongs in slot 0, so a slot that holds it elsewhere is empty. */
static void sx7_recolor_begin(SX7Recolor *r)
{
    memset(r->old, 0, sizeof(r->old));
    r->old[0] = 1;
}

/* Replace count colors, at most four, by what the program makes of them. */
static bool sx7_recolor(const SX7RecolorProgram *p, unsigned count, uint32_t *colors)
{
    SX7Lanes result[4];
    unsigned kept;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t old = colors[i < count ? i : 0];
        for (unsigned k = 0; k < 4; ++k) {
            p->input->color[k][i] = ((old >> (k == 3 ? 24 : (2 - k) * 8)) & 255) / 255.0f;
        }
    }
    p->input->covered = (1u << count) - 1;
    if (!sx7_pixel_run(p->mem, p->program, p->bundles, p->input, p->machine, p->budget, result, &kept)) {
        return false;
    }
    static const SX7Pass row = {.width = 4, .height = 1};
    for (unsigned i = 0; i < count; ++i) {
        if (kept & 1u << i) {
            const float rgba[4] = {result[0][i], result[1][i], result[2][i],
                                   p->draw->color.alpha_one ? 1 : result[3][i]};
            sx7_output(&row, p->draw, colors, NULL, i, 0, 0, false, sx7_solid(rgba));
        }
    }
    return true;
}

static inline bool sx7_recolor_covers(const SX7Triangle *t, unsigned x, unsigned y)
{
    const float *p = t->a->position.c, *q = t->b->position.c, *s = t->c->position.c;
    return sx7_inside(sx7_edge(q, s, x + 0.5f, y + 0.5f), q, s) &&
           sx7_inside(sx7_edge(s, p, x + 0.5f, y + 0.5f), s, p) &&
           sx7_inside(sx7_edge(p, q, x + 0.5f, y + 0.5f), p, q);
}

/* The covered pixels of a row have no gap, so its two ends are enough. */
static bool sx7_recolor_triangle(SX7Recolor *r, const SX7RecolorProgram *program, const SX7Pass *pass,
                                 const SX7Triangle *t, uint32_t *pixels)
{
    for (unsigned y = t->y0; y < t->y1; ++y) {
        unsigned x = t->x0, end = t->x1;
        while (x < end && !sx7_recolor_covers(t, x, y)) {
            ++x;
        }
        while (end > x && !sx7_recolor_covers(t, end - 1, y)) {
            --end;
        }
        uint32_t *row = pixels + y * pass->width;
        while (x < end) {
            unsigned slot = sx7_recolor_slot(row[x]);
            if (r->old[slot] == row[x]) {
                row[x++] = r->color[slot];
                continue;
            }
            /* A run takes four pixels as fast as one. */
            uint32_t color[4];
            unsigned count = end - x < 4 ? end - x : 4;
            memcpy(color, row + x, count * sizeof(*color));
            if (!sx7_recolor(program, count, color)) {
                return false;
            }
            for (unsigned i = 0; i < count; ++i, ++x) {
                slot = sx7_recolor_slot(row[x]);
                r->old[slot] = row[x];
                row[x] = r->color[slot] = color[i];
            }
        }
    }
    return true;
}
#endif
