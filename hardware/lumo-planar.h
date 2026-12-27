/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Specialize straight-line Utgard programs which sample three L8 images
 * at a shared varying, offset the samples, and multiply by a color
 * matrix. The general decoder has already checked every instruction.
 * Follow values through it once for this draw. Recognize operations,
 * independent of instruction encoding, register allocation and color space.
 * If any precondition fails, use the quad interpreter unchanged. */
#ifndef LUMO_PLANAR_H
#define LUMO_PLANAR_H

#include "lumo-general.h"

typedef struct {
    unsigned unit[3], uv;
    float bias[3], scale[3][3];
} SX7PlaneMatrix;

typedef struct {
    unsigned unit;
    float bias, scale;
} SX7PlaneTerm;

/* Constants include immediate values and direct uniform loads. A
 * nonconstant value is one sample, a biased sample, a product, or
 * an ordered sum of products. Never reassociate sums or distribute
 * products: rounding at a color threshold is visible. */
typedef struct {
    enum { PL_CONSTANT, PL_SAMPLE, PL_BIASED, PL_PRODUCT, PL_PAIR, PL_TRIPLE, PL_UNSUPPORTED } kind;
    float constant;
    SX7PlaneTerm terms[3];
} SX7PlaneValue;

static SX7PlaneValue sx7_plane_arg(const SX7PixelArg *arg, const SX7PlaneValue *source, unsigned k)
{
    SX7PlaneValue v = source[arg->lane[k]];
    if (arg->absolute || arg->negate) {
        if (v.kind != PL_CONSTANT) {
            return (SX7PlaneValue){.kind = PL_UNSUPPORTED};
        }
        if (arg->absolute) {
            v.constant = fabsf(v.constant);
        }
        if (arg->negate) {
            v.constant = -v.constant;
        }
    }
    return v;
}

static SX7PlaneValue sx7_plane_alu(bool add, unsigned op, SX7PlaneValue a, SX7PlaneValue b)
{
    if (op == 31) {
        return a;
    }
    /* Put constants last, and the partial sum first. */
    if (a.kind < b.kind) {
        SX7PlaneValue temp = a;
        a = b;
        b = temp;
    }
    if (!op && b.kind == PL_CONSTANT) {
        if (add && a.kind == PL_SAMPLE) {
            a.kind = PL_BIASED;
            a.terms[0].bias = b.constant;
            return a;
        }
        if (!add && (a.kind == PL_SAMPLE || a.kind == PL_BIASED)) {
            a.kind = PL_PRODUCT;
            a.terms[0].scale = b.constant;
            return a;
        }
    }
    if (!op && add && b.kind == PL_PRODUCT && (a.kind == PL_PRODUCT || a.kind == PL_PAIR)) {
        a.terms[a.kind == PL_PAIR ? 2 : 1] = b.terms[0];
        a.kind = a.kind == PL_PAIR ? PL_TRIPLE : PL_PAIR;
        return a;
    }
    return (SX7PlaneValue){.kind = PL_UNSUPPORTED};
}

/* Multipliers and adders each have two parallel pipes. Read both
 * before either writes. A forwarded product has a value even without
 * a register write. Decline scalar forwarding and other pipe types. */
static void sx7_plane_stage(SX7PlaneValue reg[16][4], SX7PlaneValue product[4],
                            const SX7PixelAlu *vec, const SX7PixelAlu *scalar, bool add)
{
    SX7PlaneValue wide[4], narrow;
    if (vec) {
        const SX7PlaneValue *a = vec->a.forward ? product : reg[vec->a.reg];
        for (unsigned k = 0; k < 4; ++k) {
            wide[k] = sx7_plane_alu(add, vec->op, sx7_plane_arg(&vec->a, a, k),
                                    sx7_plane_arg(&vec->b, reg[vec->b.reg], k));
        }
    }
    if (scalar) {
        narrow = sx7_plane_alu(add, scalar->op, sx7_plane_arg(&scalar->a, reg[scalar->a.reg], 0),
                               sx7_plane_arg(&scalar->b, reg[scalar->b.reg], 0));
    }
    if (vec && !add) {
        memcpy(product, wide, sizeof(wide));
    }
    for (unsigned k = 0; k < 4; ++k) {
        if (vec && (vec->mask & (1u << k))) {
            reg[vec->dest][k] = wide[k];
        }
        if (scalar && (scalar->mask & (1u << k))) {
            reg[scalar->dest][k] = narrow;
        }
    }
}

static bool sx7_plane_program(const SX7GeneralDraw *d, const SX7PixelBundle *code,
                              const float *uniform, SX7PlaneMatrix *out)
{
    const SX7PixelProgram *p = &d->program;
    if (__builtin_popcount(p->samplers) != 3 || p->indirect_samplers || p->indirect_uniforms ||
        p->destination || p->temporaries || !p->count || p->count > SX7_PP_INSTRUCTIONS) {
        return false;
    }
    SX7PlaneValue reg[16][4] = {0}, product[4] = {0};
    unsigned seen = 0;
    for (unsigned i = 0; i < p->count; ++i) {
        const SX7PixelBundle *b = code + i;
        unsigned pipes = b->pipes;
        if ((pipes & ((1u << PIPE_BRANCH) | (1u << PIPE_TEMP))) ||
            b->stop != (i + 1 == p->count) || (!b->stop && b->next != i + 1) ||
            b->vmul.modifier || b->smul.modifier || b->vadd.modifier || b->sadd.modifier ||
            b->sadd.a.forward || (b->vadd.a.forward && !(pipes & (1u << PIPE_VEC_MUL)))) {
            return false;
        }
        for (unsigned k = 0; k < 8; ++k) {
            reg[12 + k / 4][k % 4] = (SX7PlaneValue){.constant = b->constant[k / 4][k % 4]};
        }
        if (pipes & (1u << PIPE_VARYING)) {
            unsigned unit = b->sampler.index, uv = b->varying.first / 4;
            if (!(pipes & (1u << PIPE_SAMPLER)) || b->sampler.indirect || b->sampler.cube ||
                b->sampler.biased || b->varying.kind != LOAD_VARYING || b->varying.divide ||
                b->varying.offset != 255 || b->varying.width < 2 || (b->varying.first & 3) ||
                b->varying.dest != 15 || (seen && out->uv != uv) || (seen & (1u << unit))) {
                return false;
            }
            out->uv = uv;
            seen |= 1u << unit;
            const SX7Texture *t = &d->texture[unit];
            if (t->format != SX7_TEX_L8 || t->texel_bytes != 1 || t->cube || t->reverse ||
                t->unnormalized || t->max_lod || t->min_lod || t->nearest != t->min_nearest ||
                t->wrap[0] != SX7_EDGE || t->wrap[1] != SX7_EDGE) {
                return false;
            }
            for (unsigned k = 0; k < 3; ++k) {
                reg[14][k] = (SX7PlaneValue){.kind = PL_SAMPLE, .terms = {{.unit = unit}}};
            }
            reg[14][3] = (SX7PlaneValue){.constant = 1};
        }
        if (pipes & (1u << PIPE_UNIFORM)) {
            if (b->load.indirect || b->load.temporary || b->load.first < 0 ||
                (unsigned)b->load.first + b->load.width > d->uniforms) {
                return false;
            }
            for (unsigned k = 0; k < 4; ++k) {
                float f = k < b->load.width ? uniform[b->load.first + k] : 0;
                reg[15][k] = (SX7PlaneValue){.constant = f};
            }
        }
        sx7_plane_stage(reg, product, pipes & (1u << PIPE_VEC_MUL) ? &b->vmul : NULL,
                        pipes & (1u << PIPE_MUL) ? &b->smul : NULL, false);
        sx7_plane_stage(reg, product, pipes & (1u << PIPE_VEC_ADD) ? &b->vadd : NULL,
                        pipes & (1u << PIPE_ADD) ? &b->sadd : NULL, true);
        if (pipes & (1u << PIPE_COMBINE)) {
            /* COMBINE_SCALE reads a scalar and an unmodified vector. */
            const SX7PixelAlu *c = &b->combine;
            if (c->op != COMBINE_SCALE) {
                return false;
            }
            SX7PlaneValue a = sx7_plane_arg(&c->a, reg[c->a.reg], 0);
            SX7PlaneValue tmp[4];
            for (unsigned k = 0; k < 4; ++k) {
                tmp[k] = sx7_plane_alu(false, 0, a, reg[c->b.reg][c->b.lane[k]]);
            }
            for (unsigned k = 0; k < 4; ++k) {
                if (c->mask & (1u << k)) {
                    reg[c->dest][k] = tmp[k];
                }
            }
        }
    }
    const SX7PlaneValue *color = reg[p->output];
    if (seen != p->samplers || color[3].kind != PL_CONSTANT || color[3].constant != 1) {
        return false;
    }
    for (unsigned k = 0; k < 3; ++k) {
        if (color[k].kind != PL_TRIPLE) {
            return false;
        }
        for (unsigned j = 0; j < 3; ++j) {
            SX7PlaneTerm term = color[k].terms[j];
            if (!isfinite(term.scale) || !isfinite(term.bias)) {
                return false;
            }
            if (!k) {
                out->unit[j] = term.unit;
                out->bias[j] = term.bias;
            } else if (term.unit != out->unit[j] || term.bias != out->bias[j]) {
                return false;
            }
            out->scale[k][j] = term.scale;
        }
    }
    return ((1u << out->unit[0]) | (1u << out->unit[1]) | (1u << out->unit[2])) == seen;
}

/* First covered column to the right of the diagonal, including a
 * center exactly on it. The directed edge runs from top to bottom. */
static unsigned sx7_planar_split(const float *a, const float *b, SX7Scissor clip, unsigned y)
{
    unsigned lo = clip.left, hi = clip.right;
    while (lo < hi) {
        unsigned x = (lo + hi) / 2;
        if (sx7_edge(a, b, x + 0.5f, y + 0.5f) > 0) {
            lo = x + 1;
        } else {
            hi = x;
        }
    }
    return lo;
}

/* The interpreter runs once per touched 2x2 quad per triangle. Within
 * each pair of rows the left triangle ends at the larger split and the
 * right triangle starts at the smaller. Charge shared quads twice. */
static unsigned sx7_planar_quads(const SX7Draw *d, const SX7Vertex *v[4], SX7Scissor clip)
{
    bool tl = false, br = false;
    for (unsigned i = 0; i < 3; ++i) {
        tl |= &d->vertices[d->indices[i]] == v[0];
        br |= &d->vertices[d->indices[i]] == v[3];
    }
    unsigned diagonal = tl && br ? 0 : 1;
    const float *a = v[diagonal]->position.c, *b = v[3 - diagonal]->position.c;
    unsigned quads = 0;
    for (unsigned y = clip.top; y < clip.bottom; y = (y | 1u) + 1) {
        unsigned lo = sx7_planar_split(a, b, clip, y), hi = lo;
        if (!(y & 1) && y + 1 < clip.bottom) {
            unsigned next = sx7_planar_split(a, b, clip, y + 1);
            if (next > hi) {
                hi = next;
            } else {
                lo = next;
            }
        }
        if (hi > clip.left) {
            quads += (hi + 1) / 2 - clip.left / 2;
        }
        if (lo < clip.right) {
            quads += (clip.right + 1) / 2 - lo / 2;
        }
    }
    return quads;
}

/* One channel, with two cached horizontal filter rows. Pages may be
 * physically disjoint. No page pointer or row is reused across draws. */
typedef struct {
    const uint8_t *ram[SX7_TEXTURE_SIDE * SX7_TEXTURE_SIDE / 4096 + 1];
    struct { uint16_t lo, hi, weight; } col[SX7_TEXTURE_SIDE];
    uint16_t row[2][SX7_TEXTURE_SIDE];
    int cached[2];
} SX7Plane;

static bool sx7_planar_map(SX7Memory *mem, SX7Plane *p, const SX7Texture *t, const uint32_t *pages,
                            const SX7Vertex *v[4], unsigned uv, SX7Scissor clip)
{
    unsigned height = t->tiled ? (t->height + 15) & ~15u : t->height;
    unsigned bytes = (t->address & 4095) + t->pitch * height;
    for (unsigned i = 0; i < (bytes + 4095) / 4096; ++i) {
        p->ram[i] = mem->page(mem->opaque, pages[i]);
        if (!p->ram[i]) {
            return false;
        }
    }
    for (unsigned x = clip.left; x < clip.right; ++x) {
        SX7Axis axis = sx7_unit_axis(v, uv, 0, x, t->width, t->nearest);
        p->col[x].lo = sx7_column(t, axis.lo);
        p->col[x].hi = sx7_column(t, axis.hi);
        p->col[x].weight = axis.weight;
    }
    p->cached[0] = p->cached[1] = -1;
    return true;
}

static inline unsigned sx7_planar_byte(const SX7Plane *p, unsigned offset)
{
    return p->ram[offset >> 12][offset & 4095];
}

/* sx7_filter rounds to a byte twice, first across and then down.
 * The weighted sum plus 128 fits in an unsigned 16-bit lane. */
static void sx7_planar_row(SX7Plane *p, const SX7Texture *t, SX7Scissor clip, SX7Axis axis, uint8_t *out)
{
    unsigned top = p->cached[1] == axis.lo || (p->cached[0] != axis.lo && p->cached[0] == axis.hi);
    for (unsigned i = 0; i <= (axis.weight != 0); ++i) {
        unsigned slot = top ^ i;
        int y = i ? axis.hi : axis.lo;
        if (p->cached[slot] == y) {
            continue;
        }
        unsigned base = (t->address & 4095) + (t->tiled ? y & ~15 : y) * t->pitch;
        unsigned flip = t->tiled ? sx7_texel(0, y) : 0;
        for (unsigned x = clip.left; x < clip.right; ++x) {
            unsigned a = sx7_planar_byte(p, base + (p->col[x].lo ^ flip));
            unsigned b = sx7_planar_byte(p, base + (p->col[x].hi ^ flip));
            unsigned w = p->col[x].weight;
            p->row[slot][x] = (a * (256 - w) + b * w + 128) >> 8;
        }
        p->cached[slot] = y;
    }
    const uint16_t *a = p->row[top], *b = p->row[top ^ !!axis.weight];
    unsigned w = axis.weight;
    for (unsigned x = clip.left; x < clip.right; ++x) {
        out[x] = (a[x] * (256 - w) + b[x] * w + 128) >> 8;
    }
}

static bool sx7_planar_match(SX7Memory *mem, const SX7General *g, const SX7Draw *draw,
                              const SX7Vertex *v[4], SX7PlaneMatrix *m)
{
    if (!mem->page || draw->general >= g->count || draw->cull || draw->sprite ||
        draw->color.depth.active || sx7_color_general(&draw->color) || draw->color.alpha_coverage ||
        draw->color.alpha_one || draw->blend != SX7_REPLACE) {
        return false;
    }
    const SX7GeneralDraw *d = &g->draws[draw->general];
    return sx7_plane_program(d, g->bundles + d->program.first, g->uniforms + d->uniform, m) &&
           m->uv < draw->supplied && sx7_texture_rectangle(v, m->uv, true);
}

/* Same clamp and byte rounding as sx7_solid. Pack in BGRA order so
 * the low 32 bits have the framebuffer's AARRGGBB representation. */
static inline uint32_t sx7_planar_color(SX7Lanes bgra)
{
#ifdef __SSE2__
    __m128 clipped = _mm_min_ps(_mm_max_ps(bgra, _mm_setzero_ps()), _mm_set1_ps(1));
    __m128 bytes = _mm_add_ps(_mm_mul_ps(clipped, _mm_set1_ps(255)), _mm_set1_ps(0.5f));
    __m128i lanes = _mm_cvttps_epi32(bytes);
    __m128i words = _mm_packs_epi32(lanes, lanes);
    return _mm_cvtsi128_si32(_mm_packus_epi16(words, words));
#else
    return sx7_solid((float[]){bgra[2], bgra[1], bgra[0], bgra[3]});
#endif
}

static bool sx7_planar_draw(SX7Memory *mem, const SX7Pass *pass, SX7General *g, const SX7Draw *draw,
                             const SX7Vertex *v[4], SX7Scissor clip, const SX7PlaneMatrix *m,
                             SX7Plane planes[3], uint32_t *pixels)
{
    if (!sx7_general_map(mem, pass->directory, g, draw->general)) {
        return false;
    }
    if (clip.left >= clip.right || clip.top >= clip.bottom) {
        return true;
    }
    const SX7GeneralDraw *d = &g->draws[draw->general];
    unsigned steps = sx7_planar_quads(draw, v, clip) * d->program.count;
    if (steps > g->budget) {
        g->budget = 0;
        return false;
    }
    g->budget -= steps;
    /* The filter delivers a byte, so each product has just 256 inputs.
     * Keep its float result separate until the two ordered additions. */
    SX7Lanes product[3][256];
    for (unsigned i = 0; i < 3; ++i) {
        unsigned unit = m->unit[i];
        if (!sx7_planar_map(mem, &planes[i], &d->texture[unit], g->pages[unit], v, m->uv, clip)) {
            return false;
        }
        for (unsigned j = 0; j < 256; ++j) {
            float value = j / 255.0f + m->bias[i];
            product[i][j] = (SX7Lanes){value * m->scale[2][i], value * m->scale[1][i],
                                       value * m->scale[0][i], i == 2};
        }
    }
    for (unsigned y = clip.top; y < clip.bottom; ++y) {
        uint8_t row[3][SX7_TEXTURE_SIDE];
        for (unsigned i = 0; i < 3; ++i) {
            const SX7Texture *t = &d->texture[m->unit[i]];
            SX7Axis axis = sx7_unit_axis(v, m->uv, 1, y, t->height, t->nearest);
            sx7_planar_row(&planes[i], t, clip, axis, row[i]);
        }
        uint32_t *dst = pixels + y * pass->width;
        for (unsigned x = clip.left; x < clip.right; ++x) {
            SX7Lanes bgra = product[0][row[0][x]] + product[1][row[1][x]] + product[2][row[2][x]];
            dst[x] = sx7_planar_color(bgra);
        }
    }
    return true;
}
#endif
