/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cube maps and depth textures for the pixel programs of lumo-pixel.h.
 *
 * sx7_sample_value fetches one filtered texel as four numbers. Plain images
 * go through lumo-texture.h, which works on eight-bit colors. A depth image
 * keeps its precision here instead. sx7_cube_axis and sx7_cube_project turn a
 * direction into a face and a place on it. The caller chooses the level of
 * detail and owns the page mapping. Nothing here blocks or allocates.
 *
 * From Mesa Lima (lima_resource.c, lima_texture.c, lima_format.c): the six
 * faces of a level follow each other in memory, each rounded up to 16 rows,
 * and Z24X8 and Z16 are texel formats 0x2c and 0x12. The order of the faces
 * and the axes of each are those of OpenGL, because Mesa hands them on
 * unchanged. Mesa finds no comparison in the sampler, so a shader compares.
 *
 * Assumptions: a depth image returns its value in red, green and blue and
 * one in alpha, as the luminance formats do. Each face is filtered on its
 * own, without texels of its neighbors. */
#ifndef LUMO_SAMPLING_H
#define LUMO_SAMPLING_H

#include "lumo-texture.h"

/* The face that a direction points to: +X, -X, +Y, -Y, +Z, -Z. */
static unsigned sx7_cube_axis(const float d[3])
{
    float x = fabsf(d[0]), y = fabsf(d[1]), z = fabsf(d[2]);
    unsigned axis = z >= x && z >= y ? 2 : y >= x ? 1 : 0;
    return 2 * axis + (d[axis] < 0);
}

/* Place of a direction on a face, from 0 to 1 when it points there. Its
 * neighbors in a quad may point beside the face. */
static void sx7_cube_project(const float d[3], unsigned face, float *u, float *v)
{
    static const struct {
        int8_t axis, sign;
    } across[6] = {{2, -1}, {2, 1}, {0, 1}, {0, 1}, {0, 1}, {0, -1}},
      down[6] = {{1, -1}, {1, -1}, {2, 1}, {2, -1}, {1, -1}, {1, -1}};
    float major = face & 1 ? -d[face / 2] : d[face / 2];
    *u = sx7_finite((across[face].sign * d[across[face].axis] / major + 1) / 2);
    *v = sx7_finite((down[face].sign * d[down[face].axis] / major + 1) / 2);
}

/* Move a level to one of its faces, and return the mapping of its page. */
static const uint32_t *sx7_cube_face(SX7Texture *t, const uint32_t *mapping, unsigned face)
{
    uint32_t page = t->address >> 12;
    t->address += face * t->pitch * ((t->height + 15) & ~15u) * t->texel_bytes;
    return mapping + (t->address >> 12) - page;
}

static inline bool sx7_is_depth(const SX7Texture *t)
{
    return t->format == SX7_TEX_Z24X8 || t->format == SX7_TEX_L16;
}

static bool sx7_depth_tap(SX7Memory *mem, const SX7Texture *t, const uint32_t *mapping,
                          int x, int y, float *value)
{
    uint32_t word;
    if (x < 0 || y < 0) {
        *value = (t->border >> 16 & 255) / 255.0f;
        return true;
    }
    if (!sx7_texel_word(mem, t, mapping, x, y, &word)) {
        return false;
    }
    *value = t->format == SX7_TEX_L16 ? (word & 0xffff) / 65535.0f : (word & 0xffffff) / 16777215.0f;
    return true;
}

static bool sx7_depth_filter(SX7Memory *mem, const SX7Texture *t, const uint32_t *mapping,
                             float u, float v, float *value)
{
    float tap[2][2], scale_x = t->unnormalized ? 1 : t->width, scale_y = t->unnormalized ? 1 : t->height;
    SX7Axis x = sx7_axis(u * scale_x, t->width, t->wrap[0], t->nearest);
    SX7Axis y = sx7_axis(v * scale_y, t->height, t->wrap[1], t->nearest);
    for (unsigned k = 0; k < 4; ++k) {
        if (!sx7_depth_tap(mem, t, mapping, k & 1 ? x.hi : x.lo, k & 2 ? y.hi : y.lo, &tap[k / 2][k & 1])) {
            return false;
        }
    }
    float across = x.weight / 256.0f, down = y.weight / 256.0f;
    float top = tap[0][0] + (tap[0][1] - tap[0][0]) * across;
    float bottom = tap[1][0] + (tap[1][1] - tap[1][0]) * across;
    *value = top + (bottom - top) * down;
    return true;
}

static inline void sx7_texel_value(uint32_t texel, float out[4])
{
    for (unsigned k = 0; k < 4; ++k) {
        out[k] = ((texel >> (k == 3 ? 24 : (2 - k) * 8)) & 255) / 255.0f;
    }
}

/* `face` counts only for a cube map. */
static bool sx7_sample_value(SX7Memory *mem, const SX7Sampler *sampler, const uint32_t *mapping,
                             unsigned face, float u, float v, float out[4])
{
    const SX7Texture *base = &sampler->level[0];
    if (!base->cube && !sx7_is_depth(base)) {
        uint32_t texel;
        if (!sx7_sample_lod(mem, sampler, mapping, u, v, &texel)) {
            return false;
        }
        sx7_texel_value(texel, out);
        return true;
    }
    float weight = sampler->weight / 256.0f;
    for (unsigned i = 0; i <= (sampler->weight != 0); ++i) {
        SX7Texture level = sampler->level[i];
        const uint32_t *pages = mapping + sampler->page[i];
        float value[4] = {0, 0, 0, 1};
        if (level.cube) {
            pages = sx7_cube_face(&level, pages, face);
        }
        if (sx7_is_depth(&level)) {
            if (!sx7_depth_filter(mem, &level, pages, u, v, value)) {
                return false;
            }
            value[1] = value[2] = value[0];
        } else {
            uint32_t texel;
            if (!sx7_sample(mem, &level, pages, u, v, &texel)) {
                return false;
            }
            sx7_texel_value(texel, value);
        }
        for (unsigned k = 0; k < 4; ++k) {
            out[k] = i ? out[k] + (value[k] - out[k]) * weight : value[k];
        }
    }
    return true;
}
#endif
