/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Utgard pixel programs. Field offsets are from Mesa Lima's
 * ir/pp/codegen.h. Decode once per draw. Each register component names
 * the expression that most recently wrote it. Index zero denotes an
 * unwritten value, never an implicit zero pixel. Forward conditional
 * branches are predicated: both paths are decoded and every register the
 * skipped bundles changed becomes a per-pixel select at the target.
 * Backward branches, discard, temporary stores, framebuffer fetch and
 * all samplers but the first are declined, which hands the program to
 * the slower interpreter in lumo-pixel.h. Values follow IEEE arithmetic
 * (rcp(0) is infinity), as a skipped path or an app's own data may divide by
 * zero. The sampler takes such a coordinate as sx7_finite gives it. An
 * output color can hold any value, and sx7_unorm brings it into range. */
#ifndef LUMO_FRAGMENT_H
#define LUMO_FRAGMENT_H

#include "lumo-texture.h"

#define SX7_PP_INSTRUCTIONS 16
#define SX7_PP_NODES 128
#define SX7_PP_ROWS 16
#define SX7_PP_BRANCHES 4

typedef enum {
    SX7_FS_UNKNOWN,
    SX7_FS_SOLID,
    SX7_FS_SOLID_EDGE,
    SX7_FS_SAMPLE,
    SX7_FS_SAMPLE_EDGE,
    SX7_FS_SAMPLE_CLAMP,
    SX7_FS_MASK,
    SX7_FS_RGB,
    SX7_FS_EDGE,
    SX7_FS_PROGRAM,
    SX7_FS_GENERAL,  /* not decoded here; lumo-general.h runs it */
} SX7Fragment;

typedef enum {
    PP_NONE, PP_LITERAL, PP_UNIFORM, PP_VARYING, PP_TEXTURE,
    PP_MUL, PP_ADD, PP_MIN, PP_MAX, PP_SAT, PP_POS, PP_NEG, PP_ABS,
    PP_FLOOR, PP_CEIL, PP_FRACT, PP_RCP,
    PP_COND,   /* 1 or 0: a compared with b by mask c (1 lt, 2 eq, 4 gt) */
    PP_SELECT  /* a != 0 ? b : c */
} SX7Operation;

typedef struct {
    uint8_t op, a, b, c;
} SX7Expression;

typedef struct {
    SX7Expression nodes[SX7_PP_NODES];
    uint8_t length, rows, varyings, coord[2], color[4], lod;
    uint8_t bundles;                    /* instructions of the longest path */
    bool explicit_lod;
} SX7FragmentProgram;

/* A forward branch waiting for its target bundle. The registers hold
 * the values seen by the taken path. */
typedef struct {
    unsigned target;
    uint8_t cond, reg[12][4];
} SX7PPBranch;

typedef struct {
    SX7FragmentProgram *program;
    uint8_t reg[16][4], vec_mul[4], scalar_mul;
    SX7PPBranch pending[SX7_PP_BRANCHES];
    unsigned branches, offset;
    bool predicated, jump;
    unsigned jump_target;
} SX7PP;

static uint8_t sx7_pp_find(const SX7FragmentProgram *p, unsigned op, unsigned a, unsigned b, unsigned c)
{
    for (unsigned i = 1; i <= p->length; ++i) {
        SX7Expression e = p->nodes[i];
        if (e.op == op && e.a == a && e.b == b && e.c == c) {
            return i;
        }
    }
    return 0;
}

static uint8_t sx7_pp_lookup(const SX7FragmentProgram *p, unsigned op, unsigned a, unsigned b)
{
    return sx7_pp_find(p, op, a, b, 0);
}

static uint8_t sx7_pp_emit3(SX7FragmentProgram *p, unsigned op, unsigned a, unsigned b, unsigned c)
{
    uint8_t id = sx7_pp_find(p, op, a, b, c);
    if (!id && p->length + 1 < SX7_PP_NODES) {
        id = ++p->length;
        p->nodes[id] = (SX7Expression){op, a, b, c};
    }
    return id;
}

static uint8_t sx7_pp_emit(SX7FragmentProgram *p, unsigned op, unsigned a, unsigned b)
{
    return sx7_pp_emit3(p, op, a, b, 0);
}

static uint8_t sx7_pp_modify(SX7FragmentProgram *p, uint8_t value, bool absolute, bool negate)
{
    if (value && absolute) {
        value = sx7_pp_emit(p, PP_ABS, value, 0);
    }
    if (value && negate) {
        value = sx7_pp_emit(p, PP_NEG, value, 0);
    }
    return value;
}

static uint8_t sx7_pp_alu(SX7FragmentProgram *p, bool acc, unsigned op,
                           unsigned modifier, uint8_t a, uint8_t b)
{
    if (!a || modifier == 3) {
        return 0;
    }
    unsigned operation;
    switch (op) {
    case 0: operation = acc ? PP_ADD : PP_MUL; break;
    case 14: operation = acc ? PP_MIN : PP_NONE; break;
    case 15: operation = acc ? PP_MAX : PP_NONE; break;
    case 16: operation = acc ? PP_NONE : PP_MIN; break;
    case 17: operation = acc ? PP_NONE : PP_MAX; break;
    case 4: operation = acc ? PP_FRACT : PP_NONE; break;
    case 12: operation = acc ? PP_FLOOR : PP_NONE; break;
    case 13: operation = acc ? PP_CEIL : PP_NONE; break;
    case 31: operation = PP_NONE; break;
    default: return 0;
    }
    if (op != 31) {
        if (!operation || (operation <= PP_MAX && !b)) {
            return 0;
        }
        if (operation > PP_MAX) {
            b = 0;
        } else if (b < a && (operation == PP_MUL || operation == PP_ADD)) {
            /* Keep min and max in order. On a tie the sign of the
             * second zero survives, which a later reciprocal can see. */
            uint8_t t = a;
            a = b;
            b = t;
        }
        a = sx7_pp_emit(p, operation, a, b);
    }
    return a && modifier ? sx7_pp_emit(p, modifier == 1 ? PP_SAT : PP_POS, a, 0) : a;
}

static bool sx7_pp_write(SX7PP *s, unsigned dest, unsigned mask, const uint8_t *src)
{
    if (dest >= 12 || !mask) {
        return false;
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (mask & (1u << i)) {
            if (!src[i]) {
                return false;
            }
            s->reg[dest][i] = src[i];
        }
    }
    return true;
}

static bool sx7_pp_varying(SX7PP *s, const uint32_t *words, unsigned at, bool sampler)
{
    SX7FragmentProgram *p = s->program;
    unsigned type = sx7_field(words, at + 2, 2), perspective = sx7_field(words, at, 2);
    unsigned dest = sx7_field(words, at + 24, 4), mask = sx7_field(words, at + 28, 4);
    uint8_t result[4] = {0};
    if (!mask || (sampler && (mask & 3) != 3)) {
        return false;
    }
    if (type == 0 && !perspective) {
        unsigned align = sx7_field(words, at + 5, 2), index = sx7_field(words, at + 18, 6);
        unsigned width = align >= 2 ? 4 : 1u << align;
        unsigned first = index * width;
        if (sx7_field(words, at + 10, 4) != 15 || first + width > 12) {
            return false;
        }
        if (p->varyings <= first / 4) {
            p->varyings = first / 4 + 1;
        }
        /* A narrow load repeats across the vector register. The mask
         * picks components in place. */
        for (unsigned k = 0; k < 4; ++k) {
            result[k] = k < width ? sx7_pp_emit(p, PP_VARYING, first + k, 0) : result[k % width];
        }
    } else if (type == 1 && !perspective && !sx7_field(words, at + 6, 1)) {
        unsigned source = sx7_field(words, at + 10, 4);
        for (unsigned k = 0; k < 4; ++k) {
            unsigned lane = sx7_field(words, at + 16 + 2 * k, 2);
            result[k] = sx7_pp_modify(p, s->reg[source][lane], sx7_field(words, at + 15, 1),
                                      sx7_field(words, at + 14, 1));
        }
    } else if (type == 2 && perspective == 3 && mask == 8) {
        /* The rasterizer accepts only projected vertices with w = 1. */
        result[3] = sx7_pp_emit(p, PP_LITERAL, 0, 0x3c);
    } else {
        return false;
    }
    /* A sampler takes the value directly. Register 15 then drops it. A
     * driver's reload program writes it to an ordinary register as well. */
    if ((!sampler || dest != 15) && !sx7_pp_write(s, dest, mask, result)) {
        return false;
    }
    if (!sampler) {
        return true;
    }
    if (!result[0] || !result[1] || p->coord[0]) {
        return false;
    }
    p->coord[0] = result[0];
    p->coord[1] = result[1];
    for (unsigned k = 0; k < 4; ++k) {
        s->reg[14][k] = sx7_pp_emit(p, PP_TEXTURE, k, 0);
    }
    return s->reg[14][3] != 0;
}

static bool sx7_pp_uniform(SX7PP *s, const uint32_t *words, unsigned at)
{
    unsigned align = sx7_field(words, at + 10, 2);
    unsigned index = sx7_field(words, at + 25, 16);
    if (align == 3 || sx7_field(words, at, 2) || sx7_field(words, at + 24, 1)) {
        return false;
    }
    unsigned n = 1u << align, start = index * n;
    if (start + n > 4 * SX7_PP_ROWS) {
        return false;
    }
    SX7FragmentProgram *p = s->program;
    if (p->rows <= start / 4) {
        p->rows = start / 4 + 1;
    }
    for (unsigned k = 0; k < n; ++k) {
        s->reg[15][k] = sx7_pp_emit(p, PP_UNIFORM, start + k, 0);
    }
    return s->reg[15][n - 1] != 0;
}

static uint8_t sx7_pp_vector_arg(SX7PP *s, const uint32_t *words, unsigned at, unsigned lane,
                                  bool forward)
{
    unsigned source = sx7_field(words, at, 4), component = sx7_field(words, at + 4 + 2 * lane, 2);
    uint8_t id = forward ? s->vec_mul[component] : s->reg[source][component];
    return sx7_pp_modify(s->program, id, sx7_field(words, at + 12, 1), sx7_field(words, at + 13, 1));
}

static bool sx7_pp_vector(SX7PP *s, const uint32_t *words, unsigned at, bool acc)
{
    unsigned dest = sx7_field(words, at + 28, 4), mask = sx7_field(words, at + 32, 4);
    unsigned modifier = sx7_field(words, at + 36, 2), op = sx7_field(words, at + 38, 5);
    bool forward = acc && sx7_field(words, at + 43, 1);
    uint8_t result[4] = {0};
    if (!mask && acc) {
        return false;
    }
    for (unsigned k = 0; k < 4; ++k) {
        if (!mask || (mask & (1u << k))) {
            uint8_t a = sx7_pp_vector_arg(s, words, at, k, forward);
            uint8_t b = sx7_pp_vector_arg(s, words, at + 14, k, false);
            result[k] = sx7_pp_alu(s->program, acc, op, modifier, a, b);
            if (!result[k]) {
                return false;
            }
        }
    }
    /* A zero write mask routes the product directly to the accumulator. */
    if (!mask) {
        memcpy(s->vec_mul, result, sizeof(result));
        return true;
    }
    return sx7_pp_write(s, dest, mask, result);
}

static uint8_t sx7_pp_scalar_arg(SX7PP *s, const uint8_t (*reg)[4], const uint32_t *words, unsigned at, bool forward)
{
    unsigned source = sx7_field(words, at, 6);
    uint8_t id = forward ? s->scalar_mul : reg[source / 4][source % 4];
    return sx7_pp_modify(s->program, id, sx7_field(words, at + 6, 1), sx7_field(words, at + 7, 1));
}

static bool sx7_pp_scalar(SX7PP *s, const uint8_t (*reg)[4], const uint32_t *words, unsigned at, bool acc)
{
    unsigned dest = sx7_field(words, at + 16, 6), op = sx7_field(words, at + 25, 5);
    unsigned modifier = sx7_field(words, at + 23, 2);
    uint8_t a = sx7_pp_scalar_arg(s, reg, words, at, acc && sx7_field(words, at + 30, 1));
    uint8_t b = sx7_pp_scalar_arg(s, reg, words, at + 8, false);
    uint8_t result = sx7_pp_alu(s->program, acc, op, modifier, a, b);
    if (!result) {
        return false;
    }
    if (!sx7_field(words, at + 22, 1)) {
        s->scalar_mul = result;
        return !acc;
    }
    if (dest >= 48) {
        return false;
    }
    s->reg[dest / 4][dest % 4] = result;
    return true;
}

/* The vector and scalar units of a stage, at zero when unused. Both read
 * their registers before one of them writes. */
static bool sx7_pp_stage(SX7PP *s, const uint32_t *words, unsigned vector, unsigned scalar, bool acc)
{
    uint8_t before[16][4];
    memcpy(before, s->reg, sizeof(before));
    return (!vector || sx7_pp_vector(s, words, vector, acc)) &&
           (!scalar || sx7_pp_scalar(s, before, words, scalar, acc));
}

static bool sx7_pp_combine(SX7PP *s, const uint32_t *words, unsigned at)
{
    unsigned kind = sx7_field(words, at, 2);
    unsigned source = sx7_field(words, at + 16, 6);
    uint8_t a = sx7_pp_modify(s->program, s->reg[source / 4][source % 4],
                              sx7_field(words, at + 14, 1), sx7_field(words, at + 15, 1));
    if (!a) {
        return false;
    }
    if (kind == 3) {
        unsigned vector = sx7_field(words, at + 10, 4);
        unsigned mask = sx7_field(words, at + 22, 4);
        uint8_t result[4] = {0};
        for (unsigned k = 0; k < 4; ++k) {
            if (mask & (1u << k)) {
                unsigned component = sx7_field(words, at + 2 + 2 * k, 2);
                result[k] = sx7_pp_alu(s->program, false, 0, 0, a, s->reg[vector][component]);
            }
        }
        return sx7_pp_write(s, sx7_field(words, at + 26, 4), mask, result);
    }
    unsigned dest = sx7_field(words, at + 24, 6), op = sx7_field(words, at + 2, 4);
    if (kind || dest >= 48 || op > 1 || sx7_field(words, at + 22, 2)) {
        return false;
    }
    uint8_t value = op == 1 ? a : sx7_pp_emit(s->program, PP_RCP, a, 0);
    s->reg[dest / 4][dest % 4] = value;
    return value != 0;
}

/* The branch pipe compares two scalar registers after the other pipes
 * of its bundle have written them. Mesa encodes discard with a fixed
 * pattern, which is not supported. A taken forward branch skips to a
 * later bundle in the same program. */
static bool sx7_pp_branch(SX7PP *s, const uint32_t *words, unsigned at)
{
    if (sx7_field(words, at, 16) == 3 && sx7_field(words, at + 16, 16) == 0x7f) {
        return false;
    }
    unsigned mask = sx7_field(words, at + 18, 1) | (sx7_field(words, at + 17, 1) << 1) |
                    (sx7_field(words, at + 16, 1) << 2);
    if (sx7_field(words, at, 4) || sx7_field(words, at + 19, 11) || sx7_field(words, at + 30, 11)) {
        return false;
    }
    uint32_t raw = sx7_field(words, at + 41, 16) | (sx7_field(words, at + 57, 11) << 16);
    int32_t target = (int32_t)(raw << 5) >> 5;
    if (target <= 0 || !mask) {
        /* Backward branches are loops. A branch that is never taken is rejected
         * too, because the encoder would not emit one. */
        return false;
    }
    if (mask == 7) {
        s->jump = true;
        s->jump_target = s->offset + (unsigned)target;
        return true;
    }
    unsigned a = sx7_field(words, at + 10, 6), b = sx7_field(words, at + 4, 6);
    uint8_t left = s->reg[a / 4][a % 4], right = s->reg[b / 4][b % 4];
    if (!left || !right || s->branches == SX7_PP_BRANCHES) {
        return false;
    }
    SX7PPBranch *pending = &s->pending[s->branches];
    pending->cond = sx7_pp_emit3(s->program, PP_COND, left, right, mask);
    pending->target = s->offset + (unsigned)target;
    memcpy(pending->reg, s->reg, sizeof(pending->reg));
    if (!pending->cond) {
        return false;
    }
    s->branches++;
    s->predicated = true;
    return true;
}

/* Join every branch that targets the bundle at the current offset. The
 * taken path keeps the registers it had at the branch. */
static bool sx7_pp_join(SX7PP *s)
{
    while (s->branches && s->pending[s->branches - 1].target == s->offset) {
        SX7PPBranch *b = &s->pending[--s->branches];
        for (unsigned r = 0; r < 12; ++r) {
            for (unsigned k = 0; k < 4; ++k) {
                uint8_t taken = b->reg[r][k], fall = s->reg[r][k];
                if (taken != fall) {
                    s->reg[r][k] = taken && fall ? sx7_pp_emit3(s->program, PP_SELECT, b->cond, taken, fall) : 0;
                    if (taken && fall && !s->reg[r][k]) {
                        return false;
                    }
                }
            }
        }
    }
    for (unsigned i = 0; i < s->branches; ++i) {
        if (s->pending[i].target <= s->offset) {
            return false;
        }
    }
    s->predicated = s->branches != 0;
    return true;
}

/* Validate the length of the entire bundle before reading a field that
 * could straddle a word. Constants are available to all pipes in that
 * bundle. Uniform, sampler and forwarding registers are not persistent. */
static bool sx7_pp_instruction(SX7PP *s, const uint32_t *words, unsigned n)
{
    static const uint8_t size[] = {34, 62, 41, 43, 30, 44, 31, 30, 41, 73, 64, 64};
    unsigned fields = (words[0] >> 7) & 4095, bits = 32, at[12] = {0};
    if (!n || (words[0] & 31) != n || !fields || (fields & 0x100) || (words[0] >> 26) ||
        ((fields & 0x200) && (fields & 0x80))) {
        /* Temporary stores and framebuffer fetch are unsupported. The
         * branch and combine pipes cannot share a bundle. */
        return false;
    }
    for (unsigned k = 0; k < 12; ++k) {
        if (fields & (1u << k)) {
            at[k] = bits;
            bits += size[k];
        }
    }
    if ((bits + 31) / 32 != n) {
        return false;
    }
    memset(s->reg + 12, 0, 4 * sizeof(s->reg[0]));
    memset(s->vec_mul, 0, sizeof(s->vec_mul));
    s->scalar_mul = 0;
    for (unsigned slot = 10; slot < 12; ++slot) {
        if (at[slot]) {
            for (unsigned k = 0; k < 4; ++k) {
                unsigned raw = sx7_field(words, at[slot] + 16 * k, 16);
                uint8_t id = sx7_pp_emit(s->program, PP_LITERAL, raw & 255, raw >> 8);
                if (!id || !isfinite(sx7_half(raw))) {
                    return false;
                }
                s->reg[slot + 2][k] = id;
            }
        }
    }
    /* Texture unit zero, 2D, no indirect sampler index. The scalar
     * comes from the incoming register file or this bundle's constants,
     * before the varying pipe writes its destination. */
    if (at[1]) {
        /* A predicated sample would need per-pixel texture addressing. */
        if (!at[0] || s->predicated || sx7_field(words, at[1] + 24, 18)) {
            return false;
        }
        bool explicit_lod = sx7_field(words, at[1] + 17, 1);
        if (sx7_field(words, at[1] + 18, 1)) {
            unsigned reg = sx7_field(words, at[1], 6);
            uint8_t lod = s->reg[reg / 4][reg % 4];
            if (!lod) {
                return false;
            }
            s->program->lod = lod;
            s->program->explicit_lod = explicit_lod;
        } else if (explicit_lod) {
            return false;
        }
    }
    return (!at[0] || sx7_pp_varying(s, words, at[0], at[1] != 0)) &&
           (!at[2] || sx7_pp_uniform(s, words, at[2])) &&
           sx7_pp_stage(s, words, at[3], at[4], false) &&
           sx7_pp_stage(s, words, at[5], at[6], true) &&
           (!at[7] || sx7_pp_combine(s, words, at[7])) &&
           (!at[9] || sx7_pp_branch(s, words, at[9]));
}

static bool sx7_pp_decode(SX7Memory *mem, uint32_t root, uint32_t code, unsigned output,
                          SX7FragmentProgram *p)
{
    uint64_t pc = code & ~31u;
    unsigned length = code & 31;
    SX7PP s = {.program = p};
    *p = (SX7FragmentProgram){0};
    if (output >= 12) {
        return false;
    }
    for (unsigned i = 0; i < SX7_PP_INSTRUCTIONS; ++i) {
        uint32_t words[31];
        if (!length || length > 31 || !sx7_pp_join(&s) || !gpu_words(mem, root, pc, words, length) ||
            !sx7_pp_instruction(&s, words, length)) {
            return false;
        }
        p->bundles++;
        if (s.jump) {
            /* Skip whole bundles to an unconditional forward target. */
            if (words[0] & 32) {
                return false;
            }
            while (s.offset + length < s.jump_target) {
                s.offset += length;
                pc += 4 * length;
                length = (words[0] >> 19) & 63;
                if (!length || length > 31 || !gpu_words(mem, root, pc, words, length) || (words[0] & 32)) {
                    return false;
                }
            }
            s.jump = false;
        } else if (words[0] & 32) {
            if (s.branches) {
                return false;
            }
            memcpy(p->color, s.reg[output], sizeof(p->color));
            return p->color[0] && p->color[1] && p->color[2] && p->color[3];
        }
        s.offset += length;
        pc += 4 * length;
        length = (words[0] >> 19) & 63;
    }
    return false;
}

static bool sx7_pp_sample(SX7Memory *mem, const SX7FragmentProgram *p, const float *value,
                          const SX7Sampler *sampler, const uint32_t *mapping, uint32_t *texel)
{
    SX7Sampler selected;
    if (p->lod) {
        double lod = sx7_finite(value[p->lod]);
        if (!p->explicit_lod) {
            lod += sampler->implicit_lod;
        }
        if (!sx7_select_level(&sampler->level[0], lod, sampler->offsets, &selected)) {
            return false;
        }
        sampler = &selected;
    }
    return sx7_sample_lod(mem, sampler, mapping, sx7_finite(value[p->coord[0]]),
                          sx7_finite(value[p->coord[1]]), texel);
}

/* Helper lanes must use the same arithmetic as visible pixels to find
 * the texture footprint. Stop before the sampler for these lanes. */
static bool sx7_pp_run(SX7Memory *mem, const SX7FragmentProgram *p, const SX7Vec *varying,
                       const float *uniform, const SX7Sampler *texture, const uint32_t *mapping,
                       bool coordinates_only, float *color)
{
    float value[SX7_PP_NODES];
    uint32_t texel = 0;
    for (unsigned i = 1; i <= p->length; ++i) {
        SX7Expression e = p->nodes[i];
        unsigned a = e.a, b = e.b, c = e.c;
        switch (e.op) {
        case PP_LITERAL: value[i] = sx7_half(a | (b << 8)); break;
        case PP_UNIFORM: value[i] = uniform[a]; break;
        case PP_VARYING: value[i] = varying[a / 4].c[a % 4]; break;
        case PP_TEXTURE:
            if (coordinates_only) {
                color[0] = sx7_finite(value[p->coord[0]]);
                color[1] = sx7_finite(value[p->coord[1]]);
                return true;
            }
            if (!a && !sx7_pp_sample(mem, p, value, texture, mapping, &texel)) {
                return false;
            }
            value[i] = ((texel >> (a == 3 ? 24 : (2 - a) * 8)) & 255) / 255.0f;
            break;
        case PP_MUL: value[i] = value[a] * value[b]; break;
        case PP_ADD: value[i] = value[a] + value[b]; break;
        /* Match sx7_pixel_min/max on signed zeros and NaNs. */
        case PP_MIN: value[i] = value[a] < value[b] || isnan(value[b]) ? value[a] : value[b]; break;
        case PP_MAX: value[i] = value[a] > value[b] || isnan(value[b]) ? value[a] : value[b]; break;
        case PP_SAT: value[i] = sx7_clampf(value[a], 0, 1); break;
        case PP_POS: value[i] = value[a] > 0 ? value[a] : 0; break;
        case PP_NEG: value[i] = -value[a]; break;
        case PP_ABS: value[i] = fabsf(value[a]); break;
        case PP_FLOOR: value[i] = floorf(value[a]); break;
        case PP_CEIL: value[i] = ceilf(value[a]); break;
        case PP_FRACT: value[i] = value[a] - floorf(value[a]); break;
        case PP_RCP: value[i] = 1 / value[a]; break;
        case PP_COND:
            value[i] = ((c & 1) && value[a] < value[b]) || ((c & 2) && value[a] == value[b]) ||
                       ((c & 4) && value[a] > value[b]);
            break;
        case PP_SELECT: value[i] = value[a] != 0 ? value[b] : value[c]; break;
        default: return false;
        }
    }
    if (coordinates_only) {
        return false;
    }
    for (unsigned k = 0; k < 4; ++k) {
        color[k] = value[p->color[k]];
    }
    return true;
}

static bool sx7_pp_eval(SX7Memory *mem, const SX7FragmentProgram *p, const SX7Vec *varying,
                        const float *uniform, const SX7Sampler *texture, const uint32_t *mapping,
                        float *color)
{
    return sx7_pp_run(mem, p, varying, uniform, texture, mapping, false, color);
}

static uint8_t sx7_pp_pair(const SX7FragmentProgram *p, unsigned op, uint8_t a, uint8_t b)
{
    if (!a || !b) {
        return 0;
    }
    /* Both orders of min/max work for a texture coordinate clamp.
     * The sampler puts both signs of zero at the same texel. */
    uint8_t id = sx7_pp_lookup(p, op, a, b);
    return id ? id : sx7_pp_lookup(p, op, b, a);
}

/* Identify the saturated minimum of all eight edge distances. The
 * reduction tree and register allocation are up to the shader compiler. */
static uint8_t sx7_pp_coverage(const SX7FragmentProgram *p)
{
    uint8_t mask[SX7_PP_NODES] = {0};
    uint8_t one = sx7_pp_lookup(p, PP_LITERAL, 0, 0x3c);
    uint8_t inv_w = sx7_pp_lookup(p, PP_RCP, one, 0);
    for (unsigned i = 1; i <= p->length; ++i) {
        SX7Expression e = p->nodes[i];
        if (e.op == PP_VARYING && e.a < 8) {
            mask[i] = 1u << e.a;
        } else if (e.op == PP_MIN && mask[e.a] && mask[e.b]) {
            mask[i] = mask[e.a] | mask[e.b];
        } else if (e.op == PP_MUL && (e.a == inv_w || e.b == inv_w)) {
            mask[i] = mask[e.a == inv_w ? e.b : e.a];
        } else if (e.op == PP_SAT && mask[e.a] == 255) {
            return i;
        }
    }
    return 0;
}

/* Select an optimized evaluator only when the decoded expression for
 * every output channel matches. Other decoded programs use sx7_pp_eval. */
static SX7Fragment sx7_pp_classify(const SX7FragmentProgram *p)
{
    if (p->lod) {
        return SX7_FS_PROGRAM;
    }
    uint8_t u[12] = {0}, v[12] = {0}, tex[4] = {0};
    for (unsigned i = 1; i <= p->length; ++i) {
        SX7Expression e = p->nodes[i];
        if (e.op == PP_UNIFORM && e.a < 12) {
            u[e.a] = i;
        } else if (e.op == PP_VARYING) {
            v[e.a] = i;
        } else if (e.op == PP_TEXTURE) {
            tex[e.a] = i;
        }
    }
    uint8_t coverage = sx7_pp_coverage(p);
    if (!p->coord[0]) {
        bool solid = true, edge = true;
        for (unsigned k = 0; k < 4; ++k) {
            solid &= p->color[k] == u[k];
            edge &= p->color[k] == sx7_pp_pair(p, PP_MUL, u[k], coverage);
        }
        return solid ? SX7_FS_SOLID : edge ? SX7_FS_SOLID_EDGE : SX7_FS_PROGRAM;
    }
    bool uv0 = true, uv1 = true, uv2 = true, clamp = true, transform = true;
    for (unsigned k = 0; k < 2; ++k) {
        uint8_t uv = p->coord[k];
        uv0 &= uv == v[k];
        uv1 &= uv == v[k + 4];
        uv2 &= uv == v[k + 8];
        uint8_t upper = sx7_pp_pair(p, PP_MIN, v[k], u[k + 6]);
        clamp &= uv == sx7_pp_pair(p, PP_MAX, upper, u[k + 4]);
        uint8_t sat = sx7_pp_lookup(p, PP_SAT, v[k + 8], 0);
        uint8_t product = sx7_pp_pair(p, PP_MUL, sat, u[k + 6]);
        transform &= uv == sx7_pp_pair(p, PP_ADD, product, u[k + 4]);
    }
    bool rgb = uv0, sample = uv0, mask = uv1, edge = uv2;
    uint8_t one = sx7_pp_lookup(p, PP_LITERAL, 0, 0x3c);
    for (unsigned k = 0; k < 4; ++k) {
        uint8_t color = p->color[k];
        uint8_t a = sx7_pp_pair(p, PP_MUL, tex[k], u[4]);
        uint8_t b = sx7_pp_pair(p, PP_MUL, tex[k], u[8]);
        sample &= color == a;
        clamp &= color == b;
        edge &= color == sx7_pp_pair(p, PP_MUL, a, coverage);
        transform &= color == sx7_pp_pair(p, PP_MUL, b, coverage);
        mask &= color == sx7_pp_pair(p, PP_MUL, v[k], tex[3]);
        rgb &= color == (k == 3 ? one : tex[k]);
    }
    if (sample) {
        return SX7_FS_SAMPLE;
    }
    if (rgb) {
        return SX7_FS_RGB;
    }
    if (mask) {
        return SX7_FS_MASK;
    }
    if (clamp) {
        return SX7_FS_SAMPLE_CLAMP;
    }
    if (edge) {
        return SX7_FS_SAMPLE_EDGE;
    }
    return transform ? SX7_FS_EDGE : SX7_FS_PROGRAM;
}

/* Whether the optimized evaluator matches the expression for these uniforms.
 * It uses opacity, and a color that edge coverage scales, as weights that
 * end at one. The hardware saturates only the product, so 2 doubles a color. */
static bool sx7_pp_direct(SX7Fragment type, const float *uniform)
{
    unsigned first = type == SX7_FS_SAMPLE || type == SX7_FS_SAMPLE_EDGE ? 4 :
                     type == SX7_FS_SAMPLE_CLAMP || type == SX7_FS_EDGE ? 8 : 0;
    unsigned end = first ? first + 1 : type == SX7_FS_SOLID_EDGE ? 4 : 0;
    for (unsigned i = first; i < end; ++i) {
        if (uniform[i] > 1) {
            return false;
        }
    }
    return true;
}
#endif
