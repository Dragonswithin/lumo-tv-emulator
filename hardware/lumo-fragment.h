/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Straight-line Utgard pixel programs. Field offsets are from Mesa
 * Lima's ir/pp/codegen.h. Decode once per draw. Each register component
 * names the expression that most recently wrote it. Index zero denotes
 * an unwritten value, never an implicit zero pixel. */
#ifndef LUMO_FRAGMENT_H
#define LUMO_FRAGMENT_H

#include "lumo-texture.h"

#define SX7_PP_INSTRUCTIONS 16
#define SX7_PP_NODES 128
#define SX7_PP_ROWS 16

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
} SX7Fragment;

typedef enum {
    PP_NONE, PP_LITERAL, PP_UNIFORM, PP_VARYING, PP_TEXTURE,
    PP_MUL, PP_ADD, PP_MIN, PP_MAX, PP_SAT, PP_POS, PP_NEG, PP_ABS,
    PP_FLOOR, PP_CEIL, PP_FRACT, PP_RCP
} SX7Operation;

typedef struct {
    uint8_t op, a, b;
} SX7Expression;

typedef struct {
    SX7Expression nodes[SX7_PP_NODES];
    uint8_t length, rows, varyings, coord[2], color[4], lod;
    bool explicit_lod;
} SX7FragmentProgram;

typedef struct {
    SX7FragmentProgram *program;
    uint8_t reg[16][4], vec_mul[4], scalar_mul;
} SX7PP;

static uint8_t sx7_pp_lookup(const SX7FragmentProgram *p, unsigned op, unsigned a, unsigned b)
{
    for (unsigned i = 1; i <= p->length; ++i) {
        SX7Expression e = p->nodes[i];
        if (e.op == op && e.a == a && e.b == b) {
            return i;
        }
    }
    return 0;
}

static uint8_t sx7_pp_emit(SX7FragmentProgram *p, unsigned op, unsigned a, unsigned b)
{
    uint8_t id = sx7_pp_lookup(p, op, a, b);
    if (!id && p->length + 1 < SX7_PP_NODES) {
        id = ++p->length;
        p->nodes[id] = (SX7Expression){op, a, b};
    }
    return id;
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
        } else if (b < a) {
            /* These four binary operations commute. */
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
    if (!mask || (sampler && (dest != 15 || (mask & 3) != 3))) {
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
        /* A vec2 can be placed in either half of a vector register. */
        unsigned shift = width == 4 ? 0 : __builtin_ctz(mask);
        for (unsigned k = 0; k < width && k + shift < 4; ++k) {
            result[k + shift] = sx7_pp_emit(p, PP_VARYING, first + k, 0);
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
    if (!sampler) {
        return sx7_pp_write(s, dest, mask, result);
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

static uint8_t sx7_pp_scalar_arg(SX7PP *s, const uint32_t *words, unsigned at, bool forward)
{
    unsigned source = sx7_field(words, at, 6);
    uint8_t id = forward ? s->scalar_mul : s->reg[source / 4][source % 4];
    return sx7_pp_modify(s->program, id, sx7_field(words, at + 6, 1), sx7_field(words, at + 7, 1));
}

static bool sx7_pp_scalar(SX7PP *s, const uint32_t *words, unsigned at, bool acc)
{
    unsigned dest = sx7_field(words, at + 16, 6), op = sx7_field(words, at + 25, 5);
    unsigned modifier = sx7_field(words, at + 23, 2);
    uint8_t a = sx7_pp_scalar_arg(s, words, at, acc && sx7_field(words, at + 30, 1));
    uint8_t b = sx7_pp_scalar_arg(s, words, at + 8, false);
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

/* Validate the length of the entire bundle before reading a field that
 * could straddle a word. Constants are available to all pipes in that
 * bundle. Uniform, sampler and forwarding registers are not persistent. */
static bool sx7_pp_instruction(SX7PP *s, const uint32_t *words, unsigned n)
{
    static const uint8_t size[] = {34, 62, 41, 43, 30, 44, 31, 30, 41, 73, 64, 64};
    unsigned fields = (words[0] >> 7) & 4095, bits = 32, at[12] = {0};
    if (!n || (words[0] & 31) != n || !fields || (fields & 0x300) || (words[0] >> 26)) {
        /* Branches, temporary stores and framebuffer fetch are unsupported. */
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
        if (!at[0] || sx7_field(words, at[1] + 24, 18)) {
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
           (!at[3] || sx7_pp_vector(s, words, at[3], false)) &&
           (!at[4] || sx7_pp_scalar(s, words, at[4], false)) &&
           (!at[5] || sx7_pp_vector(s, words, at[5], true)) &&
           (!at[6] || sx7_pp_scalar(s, words, at[6], true)) &&
           (!at[7] || sx7_pp_combine(s, words, at[7]));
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
        if (!length || length > 31 || !gpu_words(mem, root, pc, words, length) ||
            !sx7_pp_instruction(&s, words, length)) {
            return false;
        }
        if (words[0] & 32) {
            memcpy(p->color, s.reg[output], sizeof(p->color));
            return p->color[0] && p->color[1] && p->color[2] && p->color[3];
        }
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
        double lod = value[p->lod];
        if (!p->explicit_lod) {
            lod += sampler->implicit_lod;
        }
        if (!sx7_select_level(&sampler->level[0], lod, sampler->offsets, &selected)) {
            return false;
        }
        sampler = &selected;
    }
    return sx7_sample_lod(mem, sampler, mapping, value[p->coord[0]], value[p->coord[1]], texel);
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
        unsigned a = e.a, b = e.b;
        switch (e.op) {
        case PP_LITERAL: value[i] = sx7_half(a | (b << 8)); break;
        case PP_UNIFORM: value[i] = uniform[a]; break;
        case PP_VARYING: value[i] = varying[a / 4].c[a % 4]; break;
        case PP_TEXTURE:
            if (coordinates_only) {
                color[0] = value[p->coord[0]];
                color[1] = value[p->coord[1]];
                return true;
            }
            if (!a && !sx7_pp_sample(mem, p, value, texture, mapping, &texel)) {
                return false;
            }
            value[i] = ((texel >> (a == 3 ? 24 : (2 - a) * 8)) & 255) / 255.0f;
            break;
        case PP_MUL: value[i] = value[a] * value[b]; break;
        case PP_ADD: value[i] = value[a] + value[b]; break;
        case PP_MIN: value[i] = fminf(value[a], value[b]); break;
        case PP_MAX: value[i] = fmaxf(value[a], value[b]); break;
        case PP_SAT: value[i] = sx7_clampf(value[a], 0, 1); break;
        case PP_POS: value[i] = fmaxf(value[a], 0); break;
        case PP_NEG: value[i] = -value[a]; break;
        case PP_ABS: value[i] = fabsf(value[a]); break;
        case PP_FLOOR: value[i] = floorf(value[a]); break;
        case PP_CEIL: value[i] = ceilf(value[a]); break;
        case PP_FRACT: value[i] = value[a] - floorf(value[a]); break;
        case PP_RCP:
            if (value[a] == 0) {
                return false;
            }
            value[i] = 1 / value[a];
            break;
        default: return false;
        }
        if (!isfinite(value[i])) {
            return false;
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
    return a && b ? sx7_pp_lookup(p, op, a < b ? a : b, a < b ? b : a) : 0;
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
#endif
