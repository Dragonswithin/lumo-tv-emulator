/* SPDX-License-Identifier: GPL-2.0-or-later */
/* General Mali-400 rasterizer. It draws the triangles whose shader needs
 * the lumo-pixel.h interpreter or whose vertices are in perspective,
 * including the pairs that lumo-commands.h expands points and lines to. It
 * also takes every draw with coverage per sample, a depth from its program
 * or a polygon offset. lumo-multisample.h draws a pass once for each sample.
 *
 * SX7General belongs to one SX7Raster and lives for one pass.
 * sx7_general_reset empties it before the command walk, sx7_general_state
 * adds a draw's program, uniforms and textures, and sx7_general_draw
 * shades it. Programs are shared between draws that use the same shader
 * address, because a job's shader memory does not change. Pixels are
 * shaded in 2x2 quads and leave through sx7_output, so depth, stencil
 * and blending match the specialized paths. lumo-recolor.h takes the draws
 * whose program only turns the present color into another one.
 *
 * Varyings are interpolated with perspective when a vertex has w other
 * than 1. Vertex position.w holds 1/w, and the shader's fragment
 * coordinate w holds the clip w, which the stock compiler inverts itself.
 * A triangle that crosses the eye plane is rejected. The coordinate
 * within a point runs down the target. The frame's flip bits, which
 * could reverse it, are not modeled. A program always runs at the middle of
 * a pixel, and only coverage and depth belong to a sample. OpenGL allows
 * both. No measurement of the hardware exists. */
#ifndef LUMO_GENERAL_H
#define LUMO_GENERAL_H

#include "lumo-draw.h"
#include "lumo-pixel.h"
#include "lumo-recolor.h"

#define SX7_GENERAL_DRAWS SX7_DRAW_LIMIT
#define SX7_GENERAL_UNIFORMS 65536u
#define SX7_GENERAL_LIMIT (1u << 26)    /* bundles times quads in one pass */

typedef struct {
    SX7PixelProgram program;
    SX7Texture texture[SX7_PIXEL_SAMPLERS];
    unsigned uniform, uniforms;         /* range within SX7General.uniforms */
} SX7GeneralDraw;

typedef struct {
    SX7PixelBundle bundles[SX7_PIXEL_BUNDLES];
    SX7GeneralDraw draws[SX7_GENERAL_DRAWS];
    float uniforms[SX7_GENERAL_UNIFORMS];
    uint32_t pages[SX7_PIXEL_SAMPLERS][SX7_MIP_PAGES];
    unsigned levels[SX7_PIXEL_SAMPLERS][SX7_LEVELS];
    SX7PixelMachine machine;
    SX7PixelInput input;
    unsigned count, bundle, uniform;
    unsigned budget;                    /* what is left of SX7_GENERAL_LIMIT */
    unsigned mapped;                    /* draw that owns pages, plus one */
    SX7Recolor recolor;                 /* of the draw that is being drawn */
} SX7General;

static inline void sx7_general_reset(SX7General *g)
{
    g->count = g->bundle = g->uniform = g->mapped = 0;
}

/* Copy the rows a program can reach. An indexed load may reach the whole
 * table, whose size is rounded up to a power of two, so its tail can
 * cross into an unmapped page. Stop there instead of failing. */
static bool sx7_general_uniforms(SX7Memory *mem, uint32_t root, const uint32_t *state,
                                 SX7General *g, SX7GeneralDraw *d)
{
    d->uniform = g->uniform;
    d->uniforms = 0;
    if (!d->program.uniforms) {
        return true;
    }
    uint32_t constants;
    unsigned rows = 1u << (state[11] & 15), needed = (d->program.uniforms + 3) / 4;
    if (rows < needed || !virtual_word(mem, root, state[11] & ~15u, &constants)) {
        return false;
    }
    rows = d->program.indirect_uniforms && rows < 1024 ? rows : needed;
    if (g->uniform + 4 * rows > SX7_GENERAL_UNIFORMS) {
        return false;
    }
    for (unsigned i = 0; i < rows; ++i) {
        uint32_t raw[2];
        if (!gpu_words(mem, root, constants + 8ULL * i, raw, 2)) {
            if (i < needed) {
                return false;
            }
            break;
        }
        for (unsigned k = 0; k < 4; ++k) {
            g->uniforms[g->uniform + 4 * i + k] = sx7_half(raw[k >> 1] >> (16 * (k & 1)));
        }
        d->uniforms = 4 * (i + 1);
    }
    g->uniform += d->uniforms;
    return true;
}

/* Prepare `draw` from its sixteen render state words. On failure *stage
 * names the part that was rejected. */
static bool sx7_general_state(SX7Memory *mem, uint32_t root, const uint32_t *state,
                              SX7General *g, SX7Draw *draw, SX7Stage *stage)
{
    unsigned output = (state[8] >> 16) & 15, k;
    *stage = SX7_STAGE_SHADER;
    if (g->count == SX7_GENERAL_DRAWS) {
        return false;
    }
    SX7GeneralDraw *d = &g->draws[g->count];
    memset(d->texture, 0, sizeof(d->texture));
    for (k = 0; k < g->count; ++k) {
        if (g->draws[k].program.code == state[9] && g->draws[k].program.output == output) {
            d->program = g->draws[k].program;
            break;
        }
    }
    if (k == g->count) {
        if (!sx7_pixel_decode(mem, root, state[9], output, &d->program, g->bundles + g->bundle,
                              SX7_PIXEL_BUNDLES - g->bundle)) {
            return false;
        }
        d->program.first = g->bundle;
        g->bundle += d->program.count;
    }
    *stage = SX7_STAGE_UNIFORMS;
    if (!sx7_general_uniforms(mem, root, state, g, d)) {
        return false;
    }
    *stage = SX7_STAGE_TEXTURE;
    unsigned available = (state[13] >> 14) & 0x3fff;
    /* The external-image program can name three planes but bind only
     * RGBA. Its other slots contain null pointers. Leave absent units
     * empty. sx7_pixel_sample rejects any quad that actually uses one. */
    for (unsigned i = 0; i < available && i < SX7_PIXEL_SAMPLERS; ++i) {
        if (!(d->program.samplers & (1u << i))) {
            continue;
        }
        uint32_t address;
        if (!virtual_word(mem, root, (state[12] & ~15u) + 4ULL * i, &address) ||
            (address && (!sx7_texture_descriptor(mem, root, address, &d->texture[i]) ||
                         d->texture[i].format == SX7_TEX_Z24S8))) {
            return false;
        }
    }
    draw->fragment = SX7_FS_GENERAL;
    draw->general = g->count++;
    return true;
}

static bool sx7_general_map(SX7Memory *mem, uint32_t root, SX7General *g, unsigned index)
{
    const SX7GeneralDraw *d = &g->draws[index];
    const SX7GeneralDraw *old = g->mapped ? &g->draws[g->mapped - 1] : NULL;
    g->mapped = 0;
    for (unsigned i = 0; i < SX7_PIXEL_SAMPLERS; ++i) {
        const SX7Texture *t = &d->texture[i];
        if (t->width && !(old && !memcmp(t, &old->texture[i], sizeof(*t))) &&
            !sx7_map_mips(mem, t, root, g->pages[i], g->levels[i])) {
            return false;
        }
    }
    g->mapped = index + 1;
    return true;
}

/* Where the four samples of a pixel lie, from its middle. ARM's public
 * material calls the pattern a rotated grid. The exact places are assumed. */
static const float sx7_sample_place[4][2] = {
    {-0.125f, -0.375f}, {0.375f, -0.125f}, {-0.375f, 0.125f}, {0.125f, 0.375f}
};

/* OpenGL's polygon offset: the steeper of the depth slopes along x and y
 * times the scale, and the units. */
static double sx7_depth_offset(const SX7Depth *depth, const SX7Triangle *t)
{
    if (depth->offset_scale == 0 && depth->offset_units == 0) {
        return 0;
    }
    const float *p = t->a->position.c, *q = t->b->position.c, *s = t->c->position.c;
    double along = 0, down = 0;
    along += p[2] * ((double)s[1] - q[1]) + q[2] * ((double)p[1] - s[1]) + s[2] * ((double)q[1] - p[1]);
    down += p[2] * ((double)s[0] - q[0]) + q[2] * ((double)p[0] - s[0]) + s[2] * ((double)q[0] - p[0]);
    return fmax(fabs(along), fabs(down)) / t->area * depth->offset_scale + depth->offset_units / 0xffffff;
}

static bool sx7_general_triangle(SX7Memory *mem, const SX7Pass *pass, SX7General *g,
                                 const SX7Draw *draw, unsigned first, bool recolors,
                                 uint32_t *pixels, uint32_t *depth)
{
    static const uint8_t lane_x[4] = {0, 1, 0, 1}, lane_y[4] = {0, 0, 1, 1};
    SX7Triangle tri;
    if (!sx7_triangle_setup(pass, draw, first, &tri)) {
        return true;
    }
    const SX7PixelProgram *program = &g->draws[draw->general].program;
    const float *p = tri.a->position.c, *q = tri.b->position.c, *s = tri.c->position.c;
    if (!(p[3] > 0 && q[3] > 0 && s[3] > 0)) {
        /* Entirely behind the eye is invisible. */
        return p[3] <= 0 && q[3] <= 0 && s[3] <= 0;
    }
    if (recolors) {
        const SX7RecolorProgram run = {mem, draw, program, g->bundles, &g->input, &g->machine, &g->budget};
        return sx7_recolor_triangle(&g->recolor, &run, pass, &tri, pixels);
    }
    bool flat = p[3] == 1 && q[3] == 1 && s[3] == 1;
    SX7PixelInput *in = &g->input;
    const SX7Color *state = &draw->color;
    const float *place = state->multisample ? sx7_sample_place[pass->sample] : NULL;
    double offset = sx7_depth_offset(&state->depth, &tri);
    in->front = state->depth.front_ccw == tri.ccw;
    for (unsigned y = tri.y0 & ~1u; y < tri.y1; y += 2) {
        for (unsigned x = tri.x0 & ~1u; x < tri.x1; x += 2) {
            SX7Lanes fa, fb, fc, z, deep;
            in->covered = 0;
            for (unsigned i = 0; i < 4; ++i) {
                unsigned px = x + lane_x[i], py = y + lane_y[i];
                fa[i] = sx7_edge(q, s, px + 0.5f, py + 0.5f);
                fb[i] = sx7_edge(s, p, px + 0.5f, py + 0.5f);
                fc[i] = sx7_edge(p, q, px + 0.5f, py + 0.5f);
                float wa = fa[i], wb = fb[i], wc = fc[i];
                if (place) {
                    float sx = px + 0.5f + place[0], sy = py + 0.5f + place[1];
                    wa = sx7_edge(q, s, sx, sy);
                    wb = sx7_edge(s, p, sx, sy);
                    wc = sx7_edge(p, q, sx, sy);
                }
                deep[i] = (p[2] * wa + q[2] * wb + s[2] * wc) / tri.area + offset;
                bool inside = px >= tri.x0 && px < tri.x1 && py >= tri.y0 && py < tri.y1 &&
                              sx7_inside(wa, q, s) && sx7_inside(wb, s, p) && sx7_inside(wc, p, q);
                in->covered |= inside << i;
                in->fragcoord[0][i] = px + 0.5f;
                in->fragcoord[1][i] = py + 0.5f;
                if (inside && program->destination) {
                    uint32_t old = pixels[py * pass->width + px];
                    for (unsigned k = 0; k < 4; ++k) {
                        in->color[k][i] = ((old >> (k == 3 ? 24 : (2 - k) * 8)) & 255) / 255.0f;
                    }
                    unsigned tile = (py / 16) * ((pass->width + 15) / 16) + px / 16;
                    in->depth[i] = draw->color.depth.active ?
                                   (depth[tile * 256 + sx7_texel(px, py)] & 0xffffff) / 16777215.0f : 0;
                }
            }
            if (!in->covered) {
                continue;
            }
            z = (p[2] * fa + q[2] * fb + s[2] * fc) / tri.area;
            SX7Lanes la = fa, lb = fb, lc = fc, sum = sx7_lanes(tri.area);
            if (!flat) {
                la = fa * p[3];
                lb = fb * q[3];
                lc = fc * s[3];
                sum = la + lb + lc;
            }
            if (draw->sprite) {
                const float *low = draw->vertices[0].position.c, *high = draw->vertices[2].position.c;
                for (unsigned k = 0; k < 2; ++k) {
                    in->point[k] = (in->fragcoord[k] - low[k]) / (high[k] - low[k]);
                }
            }
            in->fragcoord[2] = z;
            in->fragcoord[3] = tri.area / sum;
            for (unsigned n = 0; n < draw->supplied; ++n) {
                for (unsigned k = 0; k < 4; ++k) {
                    in->varying[n][k] = (tri.a->varying[n].c[k] * la + tri.b->varying[n].c[k] * lb +
                                         tri.c->varying[n].c[k] * lc) / sum;
                }
            }
            SX7Lanes color[4];
            unsigned kept;
            if (!sx7_pixel_run(mem, program, g->bundles, in, &g->machine, &g->budget, color, &kept)) {
                return false;
            }
            if (state->depth.written) {
                deep = g->machine.reg[state->depth.source][0];
            }
            for (unsigned i = 0; i < 4; ++i) {
                if (!(kept & (1u << i))) {
                    continue;
                }
                float rgba[4] = {color[0][i], color[1][i], color[2][i], color[3][i]};
                /* The alpha value covers the first of its samples, as many
                 * as it is quarters. OpenGL leaves this rule open. */
                if (state->alpha_coverage && !(sx7_clampf(rgba[3], 0, 1) * 4 >= pass->sample + 0.5f)) {
                    continue;
                }
                if (state->alpha_one) {
                    rgba[3] = 1;
                }
                sx7_output(pass, draw, pixels, depth, x + lane_x[i], y + lane_y[i], deep[i], tri.ccw,
                           sx7_solid(rgba));
            }
        }
    }
    return true;
}

static bool sx7_general_draw(SX7Memory *mem, const SX7Pass *pass, SX7General *g, const SX7Draw *draw,
                             uint32_t *pixels, uint32_t *depth)
{
    const SX7GeneralDraw *d = &g->draws[draw->general];
    if (draw->general >= g->count || !sx7_general_map(mem, pass->directory, g, draw->general)) {
        return false;
    }
    /* A shader may read a varying that the vertices do not supply. */
    memset(g->input.varying, 0, sizeof(g->input.varying));
    memset(g->input.point, 0, sizeof(g->input.point));
    g->input.uniform = g->uniforms + d->uniform;
    g->input.uniforms = d->uniforms;
    g->input.texture = d->texture;
    g->input.pages = (const uint32_t (*)[SX7_MIP_PAGES])g->pages;
    g->input.levels = (const unsigned (*)[SX7_LEVELS])g->levels;
    bool recolors = sx7_recolor_match(draw, &d->program, g->bundles);
    if (recolors) {
        sx7_recolor_begin(&g->recolor);
    }
    return sx7_general_triangle(mem, pass, g, draw, 0, recolors, pixels, depth) &&
           sx7_general_triangle(mem, pass, g, draw, 3, recolors, pixels, depth);
}
#endif
