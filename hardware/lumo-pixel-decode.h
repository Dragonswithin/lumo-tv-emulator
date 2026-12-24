/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Decoder for general Utgard pixel programs, the ones that the expression
 * decoder in lumo-fragment.h declines. sx7_pixel_decode unpacks every
 * reachable bundle once per pass and checks it, so that the interpreter
 * in lumo-pixel.h can run the result without looking at guest memory
 * again. Field offsets and operation numbers follow Mesa Lima's
 * ir/pp/codegen.h, and those of the arc tangent the public ISA notes at
 * github.com/cwabbott0/mali-isa-docs. The scaled sums, the conditional ways
 * to end or discard a pixel and the moves in the store unit, which Mesa does
 * not list, follow the stock compiler.
 *
 * Inferred, because no source shows them in use: a move takes an offset
 * register from the bits where a store of a temporary has it, and a discard
 * that names several components happens if any of them is below zero, as a
 * kill does in other shader instruction sets.
 *
 * A program is refused if it has a field without a known meaning. That
 * includes function calls, whose encoding neither source describes and which
 * the stock compiler never makes, and a cube coordinate that is kept in a
 * register. The caller owns the bundles. Nothing here blocks or allocates. */
#ifndef LUMO_PIXEL_DECODE_H
#define LUMO_PIXEL_DECODE_H

#include "lumo-texture.h"

#define SX7_PIXEL_BUNDLES 1024u  /* per pass, shared by its programs */
#define SX7_PIXEL_WORDS 2048u    /* span of one program */
#define SX7_PIXEL_VARYINGS 12u
#define SX7_PIXEL_SAMPLERS 8u
#define SX7_PIXEL_TEMPS 64       /* vec4 slots on each side of the stack base */

enum {
    PIPE_VARYING, PIPE_SAMPLER, PIPE_UNIFORM, PIPE_VEC_MUL, PIPE_MUL, PIPE_VEC_ADD,
    PIPE_ADD, PIPE_COMBINE, PIPE_TEMP, PIPE_BRANCH, PIPE_CONST0, PIPE_CONST1, PIPES
};

/* A vector operand. Scalars use swizzle component zero only. */
typedef struct {
    uint8_t reg, lane[4];
    bool absolute, negate, forward;
} SX7PixelArg;

typedef struct {
    SX7PixelArg a, b;
    uint8_t dest, mask, modifier, op;
} SX7PixelAlu;

typedef enum {
    LOAD_VARYING, LOAD_REGISTER, LOAD_NORMALIZE, LOAD_FRAGCOORD, LOAD_POINT, LOAD_FACE
} SX7PixelLoad;

/* What a pixel does after a bundle if its condition holds. A pixel that
 * ends keeps the color it has, and a discarded one leaves no trace. */
typedef enum { FLOW_NEXT, FLOW_BRANCH, FLOW_END, FLOW_DISCARD } SX7PixelFlow;

typedef struct {
    uint16_t pipes, next, target;     /* bundle indices within the program */
    bool stop;
    float constant[2][4];
    SX7PixelAlu vmul, smul, vadd, sadd, combine;
    SX7PixelArg coord;
    struct {
        uint8_t kind, divide, first, width, offset, dest, mask;
        bool cube;                    /* a direction for a cube map */
    } varying;
    struct {
        uint8_t index, offset, lod;
        bool indirect, biased, explicit_lod, cube;
    } sampler;
    struct {
        int16_t first;
        uint8_t width, offset;
        bool temporary, indirect;
    } load;
    struct {
        int16_t first;
        uint8_t width, offset, source;
        bool indirect, fetch, color, move;
    } store;
    SX7PixelAlu move;                 /* only operand a, dest and mask */
    struct {
        uint8_t flow, a, b, condition;
        uint8_t negative;             /* instead, test these components of register a */
    } branch;
} SX7PixelBundle;

typedef struct {
    uint32_t code;
    uint16_t first, count, uniforms;  /* uniforms: scalars named directly */
    uint8_t output, varyings, samplers;
    bool indirect_uniforms, indirect_samplers, temporaries, destination;
} SX7PixelProgram;

static void sx7_pixel_vector_arg(SX7PixelArg *arg, const uint32_t *words, unsigned at)
{
    arg->reg = sx7_field(words, at, 4);
    for (unsigned k = 0; k < 4; ++k) {
        arg->lane[k] = sx7_field(words, at + 4 + 2 * k, 2);
    }
    arg->absolute = sx7_field(words, at + 12, 1);
    arg->negate = sx7_field(words, at + 13, 1);
}

static void sx7_pixel_scalar_arg(SX7PixelArg *arg, const uint32_t *words, unsigned at)
{
    unsigned source = sx7_field(words, at, 6);
    arg->reg = source >> 2;
    arg->lane[0] = source & 3;
    arg->absolute = sx7_field(words, at + 6, 1);
    arg->negate = sx7_field(words, at + 7, 1);
}

static bool sx7_pixel_operation(unsigned op, bool add, bool vector)
{
    if (!add) {
        return op <= 17 || op == 31;
    }
    return op <= 15 || op == 20 || op == 21 || op == 23 || op == 31 ||
           (vector && (op == 16 || op == 17));
}

static bool sx7_pixel_vector(SX7PixelAlu *alu, const uint32_t *words, unsigned at, bool add)
{
    sx7_pixel_vector_arg(&alu->a, words, at);
    sx7_pixel_vector_arg(&alu->b, words, at + 14);
    alu->dest = sx7_field(words, at + 28, 4);
    alu->mask = sx7_field(words, at + 32, 4);
    alu->modifier = sx7_field(words, at + 36, 2);
    alu->op = sx7_field(words, at + 38, 5);
    alu->a.forward = add && sx7_field(words, at + 43, 1);
    return (!alu->mask || alu->dest < 12) && sx7_pixel_operation(alu->op, add, true);
}

static bool sx7_pixel_scalar(SX7PixelAlu *alu, const uint32_t *words, unsigned at, bool add)
{
    unsigned dest = sx7_field(words, at + 16, 6);
    sx7_pixel_scalar_arg(&alu->a, words, at);
    sx7_pixel_scalar_arg(&alu->b, words, at + 8);
    alu->dest = dest >> 2;
    alu->mask = sx7_field(words, at + 22, 1) << (dest & 3);
    alu->modifier = sx7_field(words, at + 23, 2);
    alu->op = sx7_field(words, at + 25, 5);
    alu->a.forward = add && sx7_field(words, at + 30, 1);
    return (!alu->mask || alu->dest < 12) && sx7_pixel_operation(alu->op, add, false);
}

/* The scalar by vector product and the second half of the arc tangent have
 * no opcode. */
enum { COMBINE_ATAN = 8, COMBINE_ATAN2, COMBINE_SCALE = 32, COMBINE_ATAN_END };

static bool sx7_pixel_combine(SX7PixelAlu *alu, const uint32_t *words, unsigned at)
{
    bool vector_dest = sx7_field(words, at, 1), vector_source = sx7_field(words, at + 1, 1);
    sx7_pixel_scalar_arg(&alu->a, words, at + 16);
    alu->a.absolute = sx7_field(words, at + 14, 1);
    alu->a.negate = sx7_field(words, at + 15, 1);
    if (vector_source) {
        alu->b.reg = sx7_field(words, at + 10, 4);
        for (unsigned k = 0; k < 4; ++k) {
            alu->b.lane[k] = sx7_field(words, at + 2 + 2 * k, 2);
        }
        alu->op = vector_dest ? COMBINE_SCALE : COMBINE_ATAN_END;
    } else {
        alu->op = sx7_field(words, at + 2, 4);
        if (vector_dest && alu->op == COMBINE_ATAN2) {
            sx7_pixel_scalar_arg(&alu->b, words, at + 8);
            alu->b.absolute = sx7_field(words, at + 6, 1);
            alu->b.negate = sx7_field(words, at + 7, 1);
        }
    }
    if (vector_dest) {
        alu->mask = sx7_field(words, at + 22, 4);
        alu->dest = sx7_field(words, at + 26, 4);
    } else {
        unsigned dest = sx7_field(words, at + 24, 6);
        alu->modifier = sx7_field(words, at + 22, 2);
        alu->mask = 1u << (dest & 3);
        alu->dest = dest >> 2;
    }
    if (alu->op == COMBINE_ATAN_END && sx7_field(words, at + 14, 10)) {
        return false;
    }
    return alu->mask && alu->dest < 12 && (vector_source || alu->op < 8 ||
                                           (vector_dest && alu->op <= COMBINE_ATAN2));
}

static bool sx7_pixel_varying(SX7PixelProgram *p, SX7PixelBundle *b, const uint32_t *words, unsigned at)
{
    unsigned type = sx7_field(words, at + 2, 2), perspective = sx7_field(words, at, 2);
    unsigned width = 1u << sx7_field(words, at + 5, 2);
    b->varying.dest = sx7_field(words, at + 24, 4);
    b->varying.mask = sx7_field(words, at + 28, 4);
    b->varying.width = width > 4 ? 4 : width;
    b->varying.offset = 255;
    if (b->varying.dest >= 12 && b->varying.dest != 15) {
        return false;
    }
    if (type < 2) {
        if (perspective == 1) {
            return false;
        }
        /* Projected coordinates divide by the loaded z or w. */
        b->varying.divide = perspective;
    }
    /* Type 2 is a direction for a cube map, from a varying or a register. */
    b->varying.cube = type == 2 && perspective < 2;
    if (type == 0 || (b->varying.cube && !perspective)) {
        unsigned vector = sx7_field(words, at + 10, 4);
        unsigned first = sx7_field(words, at + 18, 6) * b->varying.width;
        if (vector != 15) {
            b->varying.offset = vector * 4 + sx7_field(words, at + 16, 2);
        } else if (first + b->varying.width > 4 * SX7_PIXEL_VARYINGS) {
            return false;
        } else if (p->varyings <= first / 4) {
            p->varyings = first / 4 + 1;
        }
        b->varying.kind = LOAD_VARYING;
        b->varying.first = first;
        return true;
    }
    if (type == 3) {
        b->varying.kind = perspective ? LOAD_FACE : LOAD_POINT;
        return true;
    }
    if (type == 2 && perspective == 3) {
        b->varying.kind = LOAD_FRAGCOORD;
        return true;
    }
    b->coord.reg = sx7_field(words, at + 10, 4);
    b->coord.negate = sx7_field(words, at + 14, 1);
    b->coord.absolute = sx7_field(words, at + 15, 1);
    for (unsigned k = 0; k < 4; ++k) {
        b->coord.lane[k] = sx7_field(words, at + 16 + 2 * k, 2);
    }
    b->varying.kind = b->varying.cube || (type == 1 && !sx7_field(words, at + 6, 1)) ? LOAD_REGISTER :
                      LOAD_NORMALIZE;
    return true;
}

static bool sx7_pixel_sampler(SX7PixelProgram *p, SX7PixelBundle *b, const uint32_t *words, unsigned at)
{
    unsigned index = sx7_field(words, at + 30, 12), type = sx7_field(words, at + 24, 5);
    b->sampler.cube = type == 31;
    b->sampler.lod = sx7_field(words, at, 6);
    b->sampler.offset = sx7_field(words, at + 6, 6);
    b->sampler.explicit_lod = sx7_field(words, at + 17, 1);
    b->sampler.biased = sx7_field(words, at + 18, 1);
    b->sampler.indirect = sx7_field(words, at + 29, 1);
    b->sampler.index = index;
    if (index >= SX7_PIXEL_SAMPLERS || (type && type != 31) ||
        (b->sampler.explicit_lod && !b->sampler.biased)) {
        return false;
    }
    if (b->sampler.indirect) {
        p->samplers = (1u << SX7_PIXEL_SAMPLERS) - 1;
        p->indirect_samplers = true;
    } else {
        p->samplers |= 1u << index;
    }
    return true;
}

/* Loads and stores index in units of their own width. Temporaries sit on
 * a stack that grows down, so both signs are valid. */
static bool sx7_pixel_index(int16_t *first, uint8_t *width, unsigned align, unsigned raw, bool temporary)
{
    int index = (int16_t)raw * (1 << align);
    *width = 1u << align;
    *first = index;
    if (align == 3) {
        return false;
    }
    return temporary ? index >= -4 * SX7_PIXEL_TEMPS && index + *width <= 4 * SX7_PIXEL_TEMPS :
                       index >= 0 && index <= 4 * 1024 - *width;
}

static bool sx7_pixel_uniform(SX7PixelProgram *p, SX7PixelBundle *b, const uint32_t *words, unsigned at)
{
    unsigned source = sx7_field(words, at, 2);
    b->load.temporary = source == 3;
    b->load.offset = sx7_field(words, at + 18, 6);
    b->load.indirect = sx7_field(words, at + 24, 1);
    if ((source && source != 3) ||
        !sx7_pixel_index(&b->load.first, &b->load.width, sx7_field(words, at + 10, 2),
                         sx7_field(words, at + 25, 16), b->load.temporary)) {
        return false;
    }
    if (!b->load.temporary) {
        unsigned end = b->load.first + b->load.width;
        p->indirect_uniforms |= b->load.indirect;
        p->uniforms = p->uniforms < end ? end : p->uniforms;
    }
    p->temporaries |= b->load.temporary;
    return true;
}

/* The store unit can copy a register too. The stock compiler moves a value
 * there when the other units of a bundle are taken. Kind 0 copies a vector
 * to the register that the index names. Kind 1 copies a scalar into one
 * component of a register, and the index names the component. An offset
 * register adds to the index, as it does for a temporary. */
static bool sx7_pixel_move(SX7PixelBundle *b, const uint32_t *words, unsigned at)
{
    bool component = sx7_field(words, at, 4);
    unsigned address = sx7_field(words, at + 4, 6), scalar = sx7_field(words, at + 12, 6);
    unsigned index = sx7_field(words, at + 25, 16);
    b->store.move = true;
    b->store.offset = sx7_field(words, at + 18, 6);
    b->store.indirect = sx7_field(words, at + 24, 1);
    if ((address & 3) || sx7_field(words, at + 10, 2) != (component ? 0 : 2) || (!b->store.indirect && b->store.offset) ||
        index > (component ? 3 : 11) || (component ? address >= 48 : scalar)) {
        return false;
    }
    b->move.a.reg = (component ? scalar : address) >> 2;
    b->move.dest = component ? address >> 2 : index;
    b->move.mask = component ? 1u << index : 15;
    for (unsigned k = 0; k < 4; ++k) {
        b->move.a.lane[k] = component ? scalar & 3 : k;
    }
    return true;
}

static bool sx7_pixel_store(SX7PixelProgram *p, SX7PixelBundle *b, const uint32_t *words, unsigned at)
{
    if (sx7_field(words, at, 4) < 2) {
        return sx7_pixel_move(b, words, at);
    }
    if (sx7_field(words, at + 1, 5) == 7) {
        b->store.fetch = true;
        b->store.color = sx7_field(words, at, 1);
        b->store.source = sx7_field(words, at + 6, 4);
        p->destination = true;
        return b->store.source < 12;
    }
    p->temporaries = true;
    b->store.source = sx7_field(words, at + 4, 6);
    b->store.offset = sx7_field(words, at + 18, 6);
    b->store.indirect = sx7_field(words, at + 24, 1);
    return sx7_field(words, at, 4) == 3 &&
           sx7_pixel_index(&b->store.first, &b->store.width, sx7_field(words, at + 10, 2),
                           sx7_field(words, at + 25, 16), true) &&
           (b->store.source & 3) + b->store.width <= 4;
}

/* The first field is the kind of a flow operation. A jump (0) gives a
 * distance and the length of its target. The stock compiler turns a jump
 * to an empty exit into an end of the program (1), and a discard can have
 * a condition (3). A test for a register component below zero is a
 * discard of its own (8). It names the components in a mask, where a jump
 * has the length. */
static bool sx7_pixel_flow(SX7PixelBundle *b, const uint32_t *words, unsigned at, int *distance)
{
    unsigned extra = sx7_field(words, at + 19, 16), source = sx7_field(words, at + 35, 6);
    uint32_t target = sx7_field(words, at + 41, 16) | (sx7_field(words, at + 57, 11) << 16);
    unsigned last = sx7_field(words, at + 68, 5);
    b->branch.b = sx7_field(words, at + 4, 6);
    b->branch.a = sx7_field(words, at + 10, 6);
    b->branch.condition = sx7_field(words, at + 18, 1) | (sx7_field(words, at + 17, 1) << 1) |
                          (sx7_field(words, at + 16, 1) << 2);
    switch (sx7_field(words, at, 4)) {
    case 0:
        b->branch.flow = FLOW_BRANCH;
        *distance = (int32_t)(target << 5) >> 5;
        return !extra && !source;
    case 1:
        b->branch.flow = FLOW_END;
        return !extra && !source && !target && !last;
    case 3:
        b->branch.flow = FLOW_DISCARD;
        return extra == 15 && !source && !target && !last;
    case 8:
        if (b->branch.condition != 7 || b->branch.a || b->branch.b || extra || (source & 3) || target ||
            !last || last > 15) {
            return false;
        }
        b->branch.flow = FLOW_DISCARD;
        b->branch.a = source;
        b->branch.negative = last;
        return true;
    default:
        return false;
    }
}

/* Unpack one bundle. The branch target stays a signed word distance. */
static bool sx7_pixel_bundle(SX7PixelProgram *p, SX7PixelBundle *b, const uint32_t *words,
                             unsigned length, int *distance)
{
    static const uint8_t size[PIPES] = {34, 62, 41, 43, 30, 44, 31, 30, 41, 73, 64, 64};
    unsigned bits = 32, at[PIPES] = {0};
    *b = (SX7PixelBundle){ .pipes = (words[0] >> 7) & 4095, .stop = words[0] & 32 };
    for (unsigned k = 0; k < PIPES; ++k) {
        if (b->pipes & (1u << k)) {
            at[k] = bits;
            bits += size[k];
        }
    }
    if ((bits + 31) / 32 != length || (at[PIPE_SAMPLER] && !at[PIPE_VARYING])) {
        return false;
    }
    for (unsigned k = 0; k < 8; ++k) {
        unsigned slot = at[PIPE_CONST0 + k / 4];
        if (slot) {
            b->constant[k / 4][k % 4] = sx7_half(sx7_field(words, slot + 16 * (k % 4), 16));
        }
    }
    if ((at[PIPE_VARYING] && !sx7_pixel_varying(p, b, words, at[PIPE_VARYING])) ||
        (at[PIPE_SAMPLER] && !sx7_pixel_sampler(p, b, words, at[PIPE_SAMPLER])) ||
        (at[PIPE_UNIFORM] && !sx7_pixel_uniform(p, b, words, at[PIPE_UNIFORM])) ||
        (at[PIPE_VEC_MUL] && !sx7_pixel_vector(&b->vmul, words, at[PIPE_VEC_MUL], false)) ||
        (at[PIPE_MUL] && !sx7_pixel_scalar(&b->smul, words, at[PIPE_MUL], false)) ||
        (at[PIPE_VEC_ADD] && !sx7_pixel_vector(&b->vadd, words, at[PIPE_VEC_ADD], true)) ||
        (at[PIPE_ADD] && !sx7_pixel_scalar(&b->sadd, words, at[PIPE_ADD], true)) ||
        (at[PIPE_COMBINE] && !sx7_pixel_combine(&b->combine, words, at[PIPE_COMBINE])) ||
        (at[PIPE_TEMP] && !sx7_pixel_store(p, b, words, at[PIPE_TEMP]))) {
        return false;
    }
    /* What the varying unit makes of a direction is only known to a sampler. */
    if (b->varying.cube != b->sampler.cube ||
        (b->varying.cube && b->varying.dest != 15 && b->varying.mask)) {
        return false;
    }
    *distance = 0;
    return !at[PIPE_BRANCH] || sx7_pixel_flow(b, words, at[PIPE_BRANCH], distance);
}

/* Decode from `code`, the render state's shader word: a 32-byte aligned
 * address with the first bundle's length in the low bits. Bundles go to
 * `out`, at most `room` of them. Follow both sides of every branch and
 * stay within SX7_PIXEL_WORDS of the entry point. */
static bool sx7_pixel_decode(SX7Memory *mem, uint32_t root, uint32_t code, unsigned output,
                             SX7PixelProgram *p, SX7PixelBundle *out, unsigned room)
{
    uint16_t seen[SX7_PIXEL_WORDS] = {0}, queue[SX7_PIXEL_BUNDLES];
    unsigned pending = 0;
    *p = (SX7PixelProgram){ .code = code, .output = output };
    if (output >= 12 || !(code & 31) || !room) {
        return false;
    }
    queue[pending++] = 0;
    seen[0] = ++p->count;
    for (unsigned i = 0; i < pending; ++i) {
        unsigned offset = queue[i];
        uint32_t words[31];
        uint64_t address = (uint64_t)(code & ~31u) + 4 * offset;
        int distance;
        if (!gpu_words(mem, root, address, words, 1)) {
            return false;
        }
        unsigned length = words[0] & 31;
        if (!length || (words[0] >> 26) || !gpu_words(mem, root, address, words, length) ||
            !sx7_pixel_bundle(p, &out[i], words, length, &distance)) {
            return false;
        }
        SX7PixelBundle *b = &out[i];
        bool jump = b->branch.flow == FLOW_BRANCH && b->branch.condition;
        bool leave = jump || b->branch.flow == FLOW_END;
        bool fall = !b->stop && !(leave && b->branch.condition == 7);
        int successor[2] = {fall ? (int)(offset + length) : -1, jump ? (int)offset + distance : -1};
        if (jump && successor[1] < 0) {
            return false;
        }
        for (unsigned k = 0; k < 2; ++k) {
            int to = successor[k];
            if (to < 0) {
                continue;
            }
            if (to >= (int)SX7_PIXEL_WORDS) {
                return false;
            }
            if (!seen[to]) {
                if (p->count >= room || pending >= SX7_PIXEL_BUNDLES) {
                    return false;
                }
                seen[to] = ++p->count;
                queue[pending++] = to;
            }
            *(k ? &b->target : &b->next) = seen[to] - 1;
        }
    }
    return true;
}
#endif
