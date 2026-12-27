/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The draw record and limits shared by the Mali-400 command decoder, the
 * specialized rasterizer (lumo-raster.h) and the general one
 * (lumo-general.h), with the triangle setup before shading and the
 * per-fragment tests and blending after it that both use.
 *
 * Vertices and shaders can produce values that are infinite or not a number.
 * The hardware goes on with them, so they never fail a job here. A triangle
 * with such a corner covers no pixel, and as a color, an opacity or a depth
 * a value that is not a number counts as zero. That last rule is an
 * assumption. No measurement of the hardware exists. */
#ifndef LUMO_DRAW_H
#define LUMO_DRAW_H

#include "lumo-tiles.h"
#include "lumo-vertex.h"
#include "lumo-texture.h"
#include "lumo-fragment.h"
#include "lumo-color.h"

/* Pairs of triangles in one job. The hardware has no such limit, because
 * its polygon lists live in guest RAM. A page of text in a stock app needs
 * several hundred. Only jobs that long touch the memory behind the limit. */
#define SX7_DRAW_LIMIT 4096u
#define SX7_VERTEX_LIMIT (4 * SX7_DRAW_LIMIT)
#define SX7_ELEMENT_LIMIT (6 * SX7_DRAW_LIMIT)
#define SX7_INDEX_UNKNOWN 255u
#define SX7_VARYINGS 12u

/* The host reports a fixed pipeline stage on rejection. No guest
 * addresses, commands, shader data or image contents leave the model. */
typedef enum {
    SX7_STAGE_MMU, SX7_STAGE_BATCH, SX7_STAGE_COMMAND, SX7_STAGE_STATE, SX7_STAGE_SHADER, SX7_STAGE_UNIFORMS,
    SX7_STAGE_TEXTURE, SX7_STAGE_VERTEX, SX7_STAGE_TOPOLOGY, SX7_STAGE_RENDER, SX7_STAGE_WRITEBACK, SX7_STAGES
} SX7Stage;

typedef struct {
    uint32_t rectangles, triangles, combined_rectangles, general_programs;
} SX7DrawCounts;

typedef struct {
    SX7Vec position, varying[SX7_VARYINGS];
    float size;                       /* point size in pixels */
} SX7Vertex;

typedef struct {
    SX7Scissor clip;
    SX7Vertex vertices[4];
    uint16_t indices[6];
    uint8_t cull;
    SX7Fragment fragment;
    SX7Blend blend;
    SX7Color color;
    float uniform[SX7_PP_ROWS * 4];
    SX7FragmentProgram program;
    SX7Texture texture;
    uint8_t supplied;                 /* varyings the vertex shader wrote */
    bool sprite;                      /* a point: vertices 0 and 2 bound it */
    uint16_t general;                 /* SX7GeneralDraw of an SX7_FS_GENERAL draw */
} SX7Draw;

static inline unsigned sx7_unorm(float value)
{
    return (unsigned)(sx7_clampf(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

/* Edge functions at pixel centers, using a half-open rule along shared
 * edges. The compositor projects its vertices into framebuffer coordinates. */
static inline float sx7_edge(const float *a, const float *b, float x, float y)
{
    /* The endpoints are single-precision shader outputs. Keep both
     * products exact through subtraction before rounding the weight.
     * Otherwise the two directions of a shared diagonal can both lose
     * the same pixel (or both blend it). */
    return ((double)b[0] - a[0]) * ((double)y - a[1]) -
           ((double)b[1] - a[1]) * ((double)x - a[0]);
}

static inline bool sx7_inside(float weight, const float *a, const float *b)
{
    return weight > 0 || (weight == 0 && (a[1] > b[1] || (a[1] == b[1] && a[0] < b[0])));
}

/* Two independent 16-bit lanes. Round dst * inv / 255, then saturate
 * both additions even when the supplied color is not premultiplied. */
static inline uint32_t sx7_over_pair(uint32_t src, uint32_t dst, unsigned inv)
{
    const uint32_t mask = 0x00ff00ff;
    uint32_t n = (dst & mask) * inv + 0x00800080;
    n = ((n + ((n >> 8) & mask)) >> 8) & mask;
    n += src & mask;
    return (n & mask) | (((n >> 8) & 0x00010001) * 255);
}

static inline uint32_t sx7_over(uint32_t src, uint32_t dst)
{
    unsigned inv = 255 - (src >> 24);
    if (!inv) {
        return src;
    }
    if (!src) {
        return dst;
    }
    return sx7_over_pair(src, dst, inv) | (sx7_over_pair(src >> 8, dst >> 8, inv) << 8);
}

static inline uint32_t sx7_solid(const float *u)
{
    return (sx7_unorm(u[3]) << 24) | (sx7_unorm(u[0]) << 16) |
           (sx7_unorm(u[1]) << 8) | sx7_unorm(u[2]);
}

/* One oriented triangle, clipped to its pixel bounds. */
typedef struct {
    const SX7Vertex *a, *b, *c;
    float area;                       /* twice the area, always positive */
    unsigned x0, y0, x1, y1;
    bool ccw;
} SX7Triangle;

/* Whether the triangle can cover a pixel. A culled or empty one cannot, and
 * neither can one outside the target or the scissor. The same goes for a
 * corner without a finite place, in depth only if the draw tests depth. */
static bool sx7_triangle_setup(const SX7Pass *pass, const SX7Draw *draw, unsigned first,
                               SX7Triangle *t)
{
    t->a = &draw->vertices[draw->indices[first]];
    t->b = &draw->vertices[draw->indices[first + 1]];
    t->c = &draw->vertices[draw->indices[first + 2]];
    const float *p = t->a->position.c, *q = t->b->position.c, *s = t->c->position.c;
    /* Every x and y takes part in the area. */
    t->area = sx7_edge(p, q, s[0], s[1]);
    if (!isfinite(t->area) || !isfinite(p[3]) || !isfinite(q[3]) || !isfinite(s[3]) ||
        (draw->color.depth.active && (!isfinite(p[2]) || !isfinite(q[2]) || !isfinite(s[2])))) {
        return false;
    }
    /* Screen coordinates grow down the target. The PLBU culls clockwise
     * faces with bit 17 and counterclockwise faces with bit 18. Determine
     * facing before the edge coverage code normalizes the orientation. */
    t->ccw = t->area < 0;
    if (t->area == 0 || (draw->cull & (t->ccw ? 2 : 1))) {
        return false;
    }
    if (t->ccw) {
        const SX7Vertex *temp = t->b;
        t->b = t->c;
        t->c = temp;
        t->area = -t->area;
    }
    const SX7Scissor *clip = &draw->clip;
    t->x0 = fmaxf(clip->left, fminf(pass->width, fminf(p[0], fminf(q[0], s[0]))));
    t->y0 = fmaxf(clip->top, fminf(pass->height, fminf(p[1], fminf(q[1], s[1]))));
    t->x1 = fmaxf(0, fminf(pass->width, fminf(clip->right, ceilf(fmaxf(p[0], fmaxf(q[0], s[0]))))));
    t->y1 = fmaxf(0, fminf(pass->height, fminf(clip->bottom, ceilf(fmaxf(p[1], fmaxf(q[1], s[1]))))));
    return t->x1 > t->x0 && t->y1 > t->y0;
}

static inline bool sx7_unit_uv(double low, double high)
{
    return (low == 0 && high == 1) || (low == 1 && high == 0);
}

/* An integer rectangle of up to 2^23 pixels has exactly representable
 * half-integer edge weights at every covered center. With unit UVs,
 * interpolation reduces to one float division on each axis, on both
 * sides of the diagonal. Non-unit RGBA coordinates need an additional
 * rounding check in sx7_rgba_filter before sharing samples. */
static inline bool sx7_texture_rectangle(const SX7Vertex *v[4], unsigned uv, bool unit_only)
{
    for (unsigned k = 0; k < 2; ++k) {
        float a = v[0]->position.c[k], b = v[3]->position.c[k];
        float low = v[0]->varying[uv].c[k], high = v[3]->varying[uv].c[k];
        if (a != truncf(a) || b != truncf(b) || b - a > SX7_TEXTURE_SIDE ||
            v[1 << k]->varying[uv].c[k] != high || v[1u << (1 - k)]->varying[uv].c[k] != low ||
            (unit_only && !sx7_unit_uv(low, high))) {
            return false;
        }
    }
    return (v[3]->position.c[0] - v[0]->position.c[0]) *
           (v[3]->position.c[1] - v[0]->position.c[1]) <= 0x1p23f;
}

static inline SX7Axis sx7_unit_axis(const SX7Vertex *v[4], unsigned uv, unsigned k,
                                    unsigned i, unsigned n, bool nearest)
{
    float low = v[0]->position.c[k], high = v[3]->position.c[k];
    float distance = v[0]->varying[uv].c[k] ? high - (i + 0.5f) : (i + 0.5f) - low;
    return sx7_axis(distance / (high - low) * n, n, SX7_EDGE, nearest);
}

/* Finish one shaded pixel: alpha test, depth and stencil, then blend.
 * `z` is window depth from 0 to 1. The depth image uses the same 16x16
 * swizzle as the output tile so fragment and PP addressing agree. */
static inline void sx7_output(const SX7Pass *pass, const SX7Draw *draw, uint32_t *pixels,
                              uint32_t *stored, unsigned x, unsigned y, double z, bool ccw,
                              uint32_t src)
{
    const SX7Depth *depth = &draw->color.depth;
    if (depth->active) {
        if (!sx7_compare(draw->color.compare, src >> 24, draw->color.ref)) {
            return;
        }
        uint32_t value = z > 0 ? z < 1 ? (uint32_t)(z * 0xffffff + 0.5) : 0xffffff : 0;
        unsigned tile = (y / 16) * ((pass->width + 15) / 16) + x / 16;
        stored += tile * 256 + sx7_texel(x, y);
        if (!(depth->reload ? sx7_depth_reload(depth, ccw, src, stored) :
                              sx7_depth_test(depth, ccw, value, stored))) {
            return;
        }
    }
    uint32_t *dst = pixels + y * pass->width + x;
    *dst = draw->blend == SX7_OVER ? sx7_over(src, *dst) :
           draw->blend == SX7_COMBINE ? sx7_combine(&draw->color, src, *dst) : src;
}
#endif
