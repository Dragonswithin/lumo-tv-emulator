/* SPDX-License-Identifier: GPL-2.0-or-later */
/* General Utgard pixel processor. It runs the programs that
 * lumo-pixel-decode.h unpacks: loops, early exits, several samplers,
 * temporaries, register moves in the store unit, indirect loads,
 * derivatives and framebuffer fetch.
 *
 * sx7_pixel_run executes a 2x2 quad, one lane per pixel, so derivatives
 * and texture footprints come from real neighbours. Lanes run in
 * lockstep. When they diverge, the lane with the lowest bundle offset
 * goes first and the rest wait. A discarded lane keeps running as a
 * helper for its neighbours.
 *
 * Registers hold IEEE single precision, not the hardware's half floats,
 * matching the expression evaluator. Assumptions without a hardware
 * measurement: a NaN color or coordinate reads as zero, the round output
 * modifier rounds half to even, and the vector and scalar adders share
 * the rule that stock programs show for the multipliers: both read their
 * registers before either writes. Later pipes of a bundle do see those
 * writes. The arc tangent takes two operations with a vector between them
 * that no source describes. Here it holds the first operand, the reciprocal
 * of the second and the angle to add for its quadrant. The documented
 * product of the first two between the operations then gives the ratio. A
 * program that does anything else with the vector could tell. The caller owns all storage. Texture reads go through its
 * SX7Memory. Nothing here blocks or allocates. */
#ifndef LUMO_PIXEL_H
#define LUMO_PIXEL_H

#include "lumo-pixel-decode.h"
#include "lumo-sampling.h"

#define SX7_PIXEL_STEPS 65536u   /* bundles one quad may execute */
#define SX7_PIXEL_HELPERS 4096u  /* and how many may wait for a helper lane */

typedef float SX7Lanes __attribute__((vector_size(16)));
typedef int32_t SX7LaneMask __attribute__((vector_size(16)));

/* The inputs of one quad. Lane order is (x, y), (x+1, y), (x, y+1),
 * (x+1, y+1). Uniforms are already unpacked from half floats. */
typedef struct {
    SX7Lanes varying[SX7_PIXEL_VARYINGS][4], fragcoord[4], point[2];
    SX7Lanes depth, color[4];
    const float *uniform;
    unsigned uniforms;
    const SX7Texture *texture;
    const uint32_t (*pages)[SX7_MIP_PAGES];
    const unsigned (*levels)[SX7_LEVELS];
    bool front;
    uint8_t covered;                  /* lanes whose result is used */
} SX7PixelInput;

typedef struct {
    SX7Lanes reg[16][4], vmul[4], smul;
    SX7Lanes temp[2 * SX7_PIXEL_TEMPS][4];
} SX7PixelMachine;

static inline SX7Lanes sx7_lanes(float value)
{
    return (SX7Lanes){value, value, value, value};
}

static inline SX7Lanes sx7_pick(SX7LaneMask mask, SX7Lanes a, SX7Lanes b)
{
    return (SX7Lanes)((mask & (SX7LaneMask)a) | (~mask & (SX7LaneMask)b));
}

static inline SX7Lanes sx7_truth(SX7LaneMask mask)
{
    return sx7_pick(mask, sx7_lanes(1), sx7_lanes(0));
}

static inline SX7Lanes sx7_pixel_read(const SX7PixelArg *arg, const SX7Lanes *source, unsigned k)
{
    SX7Lanes value = source[arg->lane[k]];
    if (arg->absolute) {
        value = (SX7Lanes)((SX7LaneMask)value & 0x7fffffff);
    }
    return arg->negate ? -value : value;
}

static inline SX7Lanes sx7_each(SX7Lanes value, float (*apply)(float))
{
    for (unsigned i = 0; i < 4; ++i) {
        value[i] = apply(value[i]);
    }
    return value;
}

/* The minimum and maximum keep the numeric operand when one is NaN. */
static inline SX7Lanes sx7_pixel_min(SX7Lanes a, SX7Lanes b)
{
    return sx7_pick((a < b) | (b != b), a, b);
}

static inline SX7Lanes sx7_pixel_max(SX7Lanes a, SX7Lanes b)
{
    return sx7_pick((a > b) | (b != b), a, b);
}

static inline SX7Lanes sx7_pixel_modify(SX7Lanes value, unsigned modifier)
{
    switch (modifier) {
    case 1: return sx7_pixel_min(sx7_pixel_max(value, sx7_lanes(0)), sx7_lanes(1));
    case 2: return sx7_pixel_max(value, sx7_lanes(0));
    case 3: return sx7_each(value, rintf);
    default: return value;
    }
}

/* Operations 0 to 7 scale a product or a sum by a signed power of two.
 * The adder has no 1/16: it uses number 4 for the fraction. */
static const float sx7_pixel_scale[8] = {1, 2, 4, 8, 0.0625f, 0.125f, 0.25f, 0.5f};

/* The operation numbers 8 to 15 test truth and order in both pipes, but
 * the two pipes give them different meanings. */
static SX7Lanes sx7_pixel_multiply(unsigned op, SX7Lanes a, SX7Lanes b)
{
    SX7Lanes zero = {0};
    switch (op) {
    case 8: return sx7_truth(a == zero);
    case 9: return sx7_truth((a != zero) & (b != zero));
    case 10: return sx7_truth((a != zero) | (b != zero));
    case 11: return sx7_truth((a != zero) ^ (b != zero));
    case 12: return sx7_truth(a != b);
    case 13: return sx7_truth(a > b);
    case 14: return sx7_truth(a >= b);
    case 15: return sx7_truth(a == b);
    case 16: return sx7_pixel_min(a, b);
    case 17: return sx7_pixel_max(a, b);
    case 31: return a;
    default: return op ? a * b * sx7_pixel_scale[op] : a * b;
    }
}

/* Mesa encodes a derivative as the operand and its negation, one per
 * neighbour. The first operand comes from the higher coordinate. */
static SX7Lanes sx7_pixel_add(unsigned op, SX7Lanes a, SX7Lanes b, SX7Lanes condition)
{
    switch (op) {
    case 0: return a + b;
    case 1: case 2: case 3: case 5: case 6: case 7: return (a + b) * sx7_pixel_scale[op];
    case 4: return a - sx7_each(a, floorf);
    case 8: return sx7_truth(a != b);
    case 9: return sx7_truth(a > b);
    case 10: return sx7_truth(a >= b);
    case 11: return sx7_truth(a == b);
    case 12: return sx7_each(a, floorf);
    case 13: return sx7_each(a, ceilf);
    case 14: return sx7_pixel_min(a, b);
    case 15: return sx7_pixel_max(a, b);
    case 20: return (SX7Lanes){a[1], a[1], a[3], a[3]} + (SX7Lanes){b[0], b[0], b[2], b[2]};
    case 21: return (SX7Lanes){a[2], a[3], a[2], a[3]} + (SX7Lanes){b[0], b[1], b[0], b[1]};
    case 23: return sx7_pick(condition != sx7_lanes(0), a, b);
    default: return a;
    }
}

/* The trigonometric tables take the angle in turns. */
static float sx7_pixel_special(unsigned op, float x)
{
    switch (op) {
    case 0: return 1 / x;
    case 2: return sqrtf(x);
    case 3: return 1 / sqrtf(x);
    case 4: return exp2f(x);
    case 5: return log2f(x);
    case 6: return sinf((x - floorf(x)) * 6.28318531f);
    case 7: return cosf((x - floorf(x)) * 6.28318531f);
    default: return x;
    }
}

static inline void sx7_pixel_write(SX7Lanes *reg, unsigned mask, const SX7Lanes *value, SX7LaneMask live)
{
    for (unsigned k = 0; k < 4; ++k) {
        if (mask & (1u << k)) {
            reg[k] = sx7_pick(live, value[k], reg[k]);
        }
    }
}

static void sx7_pixel_vector_unit(const SX7PixelMachine *m, const SX7PixelAlu *alu, bool add, SX7Lanes result[4])
{
    const SX7Lanes *a = add && alu->a.forward ? m->vmul : m->reg[alu->a.reg], *b = m->reg[alu->b.reg];
    if (add && (alu->op == 16 || alu->op == 17)) {
        SX7Lanes sum = sx7_pixel_read(&alu->a, a, 0);
        for (unsigned k = 1; k < alu->op - 13u; ++k) {
            sum += sx7_pixel_read(&alu->a, a, k);
        }
        sum = sx7_pixel_modify(sum, alu->modifier);
        for (unsigned k = 0; k < 4; ++k) {
            result[k] = sum;
        }
    } else {
        for (unsigned k = 0; k < 4; ++k) {
            SX7Lanes x = sx7_pixel_read(&alu->a, a, k), y = sx7_pixel_read(&alu->b, b, k);
            x = add ? sx7_pixel_add(alu->op, x, y, m->smul) : sx7_pixel_multiply(alu->op, x, y);
            result[k] = sx7_pixel_modify(x, alu->modifier);
        }
    }
}

static SX7Lanes sx7_pixel_scalar_unit(const SX7PixelMachine *m, const SX7PixelAlu *alu, bool add)
{
    SX7Lanes b = sx7_pixel_read(&alu->b, m->reg[alu->b.reg], 0);
    SX7PixelArg forward = alu->a;
    forward.lane[0] = 0;
    SX7Lanes a = add && alu->a.forward ? sx7_pixel_read(&forward, &m->smul, 0) :
                                         sx7_pixel_read(&alu->a, m->reg[alu->a.reg], 0);
    SX7Lanes value = add ? sx7_pixel_add(alu->op, a, b, m->smul) : sx7_pixel_multiply(alu->op, a, b);
    return sx7_pixel_modify(value, alu->modifier);
}

/* The vector and scalar units of a stage, either NULL when unused. Both
 * read their registers before one of them writes. */
static void sx7_pixel_stage(SX7PixelMachine *m, const SX7PixelAlu *vector, const SX7PixelAlu *scalar,
                            bool add, SX7LaneMask live)
{
    SX7Lanes wide[4], narrow[4];
    if (vector) {
        sx7_pixel_vector_unit(m, vector, add, wide);
    }
    if (scalar) {
        narrow[0] = narrow[1] = narrow[2] = narrow[3] = sx7_pixel_scalar_unit(m, scalar, add);
    }
    if (vector) {
        if (!add) {
            memcpy(m->vmul, wide, sizeof(wide));
        }
        sx7_pixel_write(m->reg[vector->dest], vector->mask, wide, live);
    }
    if (scalar) {
        if (!add) {
            m->smul = narrow[0];
        }
        sx7_pixel_write(m->reg[scalar->dest], scalar->mask, narrow, live);
    }
}

/* The first half of the arc tangent of y, or of y and x. */
static void sx7_pixel_arc(bool two, SX7Lanes y, SX7Lanes x, SX7Lanes result[4])
{
    result[0] = y;
    result[1] = sx7_lanes(1);
    result[2] = result[3] = sx7_lanes(0);
    for (unsigned i = 0; two && i < 4; ++i) {
        result[1][i] = x[i] == 0 && y[i] == 0 ? 0 : 1 / x[i];
        result[2][i] = signbit(x[i]) ? copysignf(3.14159265f, y[i]) : 0;
    }
}

static void sx7_pixel_combine_pipe(SX7PixelMachine *m, const SX7PixelAlu *alu, SX7LaneMask live)
{
    SX7Lanes a = sx7_pixel_read(&alu->a, m->reg[alu->a.reg], 0), result[4];
    if (alu->op == COMBINE_ATAN || alu->op == COMBINE_ATAN2) {
        sx7_pixel_arc(alu->op == COMBINE_ATAN2, a, sx7_pixel_read(&alu->b, m->reg[alu->b.reg], 0), result);
        sx7_pixel_write(m->reg[alu->dest], alu->mask, result, live);
        return;
    }
    if (alu->op == COMBINE_ATAN_END) {
        const SX7Lanes *source = m->reg[alu->b.reg];
        a = sx7_each(source[alu->b.lane[0]], atanf) + source[alu->b.lane[2]];
    } else if (alu->op != COMBINE_SCALE) {
        for (unsigned i = 0; alu->op != 1 && i < 4; ++i) {
            a[i] = sx7_pixel_special(alu->op, a[i]);
        }
        a = sx7_pixel_modify(a, alu->modifier);
    }
    for (unsigned k = 0; k < 4; ++k) {
        result[k] = alu->op == COMBINE_SCALE ? a * m->reg[alu->b.reg][alu->b.lane[k]] : a;
    }
    sx7_pixel_write(m->reg[alu->dest], alu->mask, result, live);
}

/* An index register counts in units of the access width. Lanes that do
 * not contribute may hold any value, so they read element zero. */
static bool sx7_pixel_offset(const SX7PixelMachine *m, unsigned reg, unsigned lane, unsigned wanted,
                             unsigned width, int *offset)
{
    float value = m->reg[reg >> 2][reg & 3][lane];
    if (value >= -4096 && value <= 4096) {
        *offset = (int)floorf(value) * (int)width;
        return true;
    }
    *offset = 0;
    return !(wanted & (1u << lane));
}

static bool sx7_pixel_load(SX7PixelMachine *m, const SX7PixelBundle *b, const SX7PixelInput *in,
                           unsigned wanted)
{
    SX7Lanes *out = m->reg[15];
    int limit = b->load.temporary ? 4 * SX7_PIXEL_TEMPS : (int)in->uniforms;
    int lowest = b->load.temporary ? -limit : 0;
    for (unsigned k = 0; k < 4; ++k) {
        out[k] = sx7_lanes(0);
    }
    for (unsigned i = 0; i < 4; ++i) {
        int first = b->load.first, offset = 0;
        if (b->load.indirect && !sx7_pixel_offset(m, b->load.offset, i, wanted, b->load.width, &offset)) {
            return false;
        }
        first += offset;
        if (first < lowest || first + b->load.width > limit) {
            if (wanted & (1u << i)) {
                return false;
            }
            continue;
        }
        for (unsigned k = 0; k < b->load.width; ++k) {
            unsigned at = first + k - lowest;
            out[k][i] = b->load.temporary ? m->temp[at / 4][at % 4][i] : in->uniform[at];
        }
    }
    return true;
}

static bool sx7_pixel_save(SX7PixelMachine *m, const SX7PixelBundle *b, unsigned live, unsigned wanted)
{
    for (unsigned i = 0; i < 4; ++i) {
        int offset = 0;
        if (!(live & (1u << i))) {
            continue;
        }
        if (b->store.indirect && !sx7_pixel_offset(m, b->store.offset, i, wanted, b->store.width, &offset)) {
            return false;
        }
        int first = b->store.first + offset + 4 * SX7_PIXEL_TEMPS;
        if (first < 0 || first + b->store.width > 8 * SX7_PIXEL_TEMPS) {
            if (wanted & (1u << i)) {
                return false;
            }
            continue;
        }
        for (unsigned k = 0; k < b->store.width; ++k) {
            m->temp[(first + k) / 4][(first + k) % 4][i] = m->reg[b->store.source >> 2][(b->store.source & 3) + k][i];
        }
    }
    return true;
}

/* A copy between registers. An offset register moves it to another one, or
 * within the four components of one. */
static bool sx7_pixel_copy(SX7PixelMachine *m, const SX7PixelBundle *b, unsigned live, unsigned wanted,
                           SX7LaneMask mask)
{
    SX7Lanes value[4];
    for (unsigned k = 0; k < 4; ++k) {
        value[k] = sx7_pixel_read(&b->move.a, m->reg[b->move.a.reg], k);
    }
    if (!b->store.indirect) {
        sx7_pixel_write(m->reg[b->move.dest], b->move.mask, value, mask);
        return true;
    }
    bool component = b->move.mask != 15;
    int first = component ? __builtin_ctz(b->move.mask) : b->move.dest, limit = component ? 4 : 12;
    int at[4];
    for (unsigned i = 0; i < 4; ++i) {
        if (!sx7_pixel_offset(m, b->store.offset, i, live & wanted, 1, &at[i])) {
            return false;
        }
        at[i] += first;
        if (at[i] < 0 || at[i] >= limit) {
            if (live & wanted & (1u << i)) {
                return false;
            }
            at[i] = -1;
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (!(live & (1u << i)) || at[i] < 0) {
            continue;
        }
        if (component) {
            m->reg[b->move.dest][at[i]][i] = value[0][i];
        } else {
            for (unsigned k = 0; k < 4; ++k) {
                m->reg[at[i]][k][i] = value[k][i];
            }
        }
    }
    return true;
}

/* One footprint serves the whole quad, like the rasterizer's own sampler
 * selection. Every lane is fetched because a helper lane's color can
 * feed a later derivative. */
static bool sx7_pixel_sample(SX7Memory *mem, SX7PixelMachine *m, const SX7PixelBundle *b,
                             const SX7PixelInput *in, const SX7Lanes *coord, SX7Lanes lod, unsigned live)
{
    unsigned index = b->sampler.index;
    if (b->sampler.indirect) {
        unsigned lane = __builtin_ctz(live);
        float offset = m->reg[b->sampler.offset >> 2][b->sampler.offset & 3][lane];
        if (!(offset >= 0 && offset < SX7_PIXEL_SAMPLERS - index)) {
            return false;
        }
        index += (unsigned)offset;
    }
    const SX7Texture *t = &in->texture[index];
    if (!t->width || t->cube != b->sampler.cube) {
        return false;
    }
    float u[4], v[4], direction[4][3];
    for (unsigned i = 0; i < 4; ++i) {
        u[i] = sx7_finite(coord[0][i]);
        v[i] = sx7_finite(coord[1][i]);
        if (t->cube) {
            memcpy(direction[i], (const float[]){u[i], v[i], sx7_finite(coord[2][i])}, sizeof(direction[i]));
            /* The footprint needs all places on one face. */
            sx7_cube_project(direction[i], sx7_cube_axis(direction[0]), &u[i], &v[i]);
        }
    }
    double footprint2 = 0;
    for (unsigned i = 1; i < 3; ++i) {
        double du = ((double)u[i] - u[0]) * (t->unnormalized ? 1 : t->width);
        double dv = ((double)v[i] - v[0]) * (t->unnormalized ? 1 : t->height);
        footprint2 = fmax(footprint2, du * du + dv * dv);
    }
    SX7Sampler sampler;
    if (!b->sampler.biased && !sx7_select_lod(t, footprint2, in->levels[index], &sampler)) {
        return false;
    }
    for (unsigned i = 0; i < 4; ++i) {
        float texel[4];
        unsigned face = 0;
        if (b->sampler.biased) {
            double level = sx7_finite(lod[i]) + (b->sampler.explicit_lod ? 0 : sx7_implicit_lod(footprint2));
            if (!sx7_select_level(t, level, in->levels[index], &sampler)) {
                return false;
            }
        }
        if (t->cube) {
            face = sx7_cube_axis(direction[i]);
            sx7_cube_project(direction[i], face, &u[i], &v[i]);
        }
        if (!sx7_sample_value(mem, &sampler, in->pages[index], face, u[i], v[i], texel)) {
            return false;
        }
        for (unsigned k = 0; k < 4; ++k) {
            m->reg[14][k][i] = texel[k];
        }
    }
    return true;
}

static bool sx7_pixel_varying_pipe(SX7Memory *mem, SX7PixelMachine *m, const SX7PixelBundle *b,
                                   const SX7PixelInput *in, unsigned live, unsigned wanted, SX7LaneMask mask)
{
    SX7Lanes value[4] = {0}, lod = m->reg[b->sampler.lod >> 2][b->sampler.lod & 3];
    unsigned width = b->varying.width;
    switch (b->varying.kind) {
    case LOAD_VARYING:
        for (unsigned i = 0; i < 4; ++i) {
            int offset = 0;
            if (b->varying.offset != 255 && !sx7_pixel_offset(m, b->varying.offset, i, wanted, width, &offset)) {
                return false;
            }
            int first = b->varying.first + offset;
            if (first < 0 || first + width > 4 * SX7_PIXEL_VARYINGS) {
                if (wanted & (1u << i)) {
                    return false;
                }
                first = 0;
            }
            for (unsigned k = 0; k < width; ++k) {
                value[k][i] = in->varying[(first + k) / 4][(first + k) % 4][i];
            }
        }
        break;
    case LOAD_REGISTER:
    case LOAD_NORMALIZE:
        for (unsigned k = 0; k < 4; ++k) {
            value[k] = sx7_pixel_read(&b->coord, m->reg[b->coord.reg], k);
        }
        break;
    case LOAD_FRAGCOORD:
        memcpy(value, in->fragcoord, sizeof(value));
        break;
    case LOAD_POINT:
        /* The stock driver reads the fragment's w here too. */
        memcpy(value, in->point, sizeof(in->point));
        value[3] = in->fragcoord[3];
        break;
    default:
        for (unsigned k = 0; k < 4; ++k) {
            value[k] = sx7_lanes(in->front);
        }
        break;
    }
    if (b->varying.kind == LOAD_NORMALIZE) {
        SX7Lanes square = value[0] * value[0] + value[1] * value[1] + value[2] * value[2];
        SX7Lanes scale = 1 / sx7_each(square, sqrtf);
        for (unsigned k = 0; k < 4; ++k) {
            value[k] *= scale;
        }
    }
    if (b->varying.divide) {
        SX7Lanes divisor = value[b->varying.divide];
        for (unsigned k = 0; k < 4; ++k) {
            value[k] /= divisor;
        }
    }
    if (b->pipes & (1u << PIPE_SAMPLER)) {
        if (!sx7_pixel_sample(mem, m, b, in, value, lod, live)) {
            return false;
        }
    }
    /* Destination 15 feeds only the sampler. In a register, a narrow
     * load repeats across the vector and the mask picks components in
     * place. */
    if (b->varying.dest != 15 && b->varying.mask) {
        if (b->varying.kind == LOAD_VARYING) {
            for (unsigned k = width; k < 4; ++k) {
                value[k] = value[k % width];
            }
        }
        sx7_pixel_write(m->reg[b->varying.dest], b->varying.mask, value, mask);
    }
    return true;
}

/* The flow operation of a bundle sees what the bundle's other pipes wrote. */
static inline bool sx7_pixel_condition(const SX7PixelMachine *m, const SX7PixelBundle *b, unsigned lane)
{
    unsigned condition = b->branch.condition;
    if (b->branch.negative) {
        const SX7Lanes *reg = m->reg[b->branch.a >> 2];
        bool below = false;
        for (unsigned k = 0; k < 4; ++k) {
            below |= (b->branch.negative >> k & 1) && reg[k][lane] < 0;
        }
        return below;
    }
    float x = m->reg[b->branch.a >> 2][b->branch.a & 3][lane];
    float y = m->reg[b->branch.b >> 2][b->branch.b & 3][lane];
    return condition == 7 || ((condition & 1) && x < y) || ((condition & 2) && x == y) ||
           ((condition & 4) && x > y);
}

/* Run one quad. On success `color` holds the output register and the
 * return value of *kept the covered lanes that were not discarded.
 * `budget` counts bundles for the whole pass and bounds guest loops. */
static bool sx7_pixel_run(SX7Memory *mem, const SX7PixelProgram *p, const SX7PixelBundle *bundles,
                          const SX7PixelInput *in, SX7PixelMachine *m, unsigned *budget,
                          SX7Lanes color[4], unsigned *kept)
{
    unsigned at[4] = {0}, running = 15, alive = in->covered;
    /* Registers and temporaries start undefined. Zero keeps a run repeatable. */
    memset(m->reg, 0, sizeof(m->reg));
    if (p->temporaries) {
        memset(m->temp, 0, sizeof(m->temp));
    }
    for (unsigned step = 0; running; ++step) {
        /* Only helpers are left. */
        if (!(running & alive)) {
            break;
        }
        /* A helper's coordinates can be outside the triangle, where the
         * program may loop without end. Stop waiting for it eventually. */
        unsigned eligible = step < SX7_PIXEL_HELPERS ? running : running & alive;
        unsigned bundle = ~0u, live = 0;
        for (unsigned i = 0; i < 4; ++i) {
            if ((eligible & (1u << i)) && at[i] < bundle) {
                bundle = at[i];
            }
        }
        for (unsigned i = 0; i < 4; ++i) {
            live |= (running & (1u << i)) && at[i] == bundle ? 1u << i : 0;
        }
        if (step == SX7_PIXEL_STEPS || !*budget) {
            return false;
        }
        --*budget;
        const SX7PixelBundle *b = &bundles[p->first + bundle];
        unsigned wanted = live & alive, pipes = b->pipes;
        SX7LaneMask mask = {-(int)(live & 1), -(int)((live >> 1) & 1), -(int)((live >> 2) & 1),
                            -(int)((live >> 3) & 1)};
        for (unsigned k = 0; k < 4; ++k) {
            m->reg[12][k] = sx7_lanes(b->constant[0][k]);
            m->reg[13][k] = sx7_lanes(b->constant[1][k]);
        }
        if (((pipes & (1u << PIPE_VARYING)) && !sx7_pixel_varying_pipe(mem, m, b, in, live, wanted, mask)) ||
            ((pipes & (1u << PIPE_UNIFORM)) && !sx7_pixel_load(m, b, in, wanted))) {
            return false;
        }
        sx7_pixel_stage(m, pipes & (1u << PIPE_VEC_MUL) ? &b->vmul : NULL,
                        pipes & (1u << PIPE_MUL) ? &b->smul : NULL, false, mask);
        sx7_pixel_stage(m, pipes & (1u << PIPE_VEC_ADD) ? &b->vadd : NULL,
                        pipes & (1u << PIPE_ADD) ? &b->sadd : NULL, true, mask);
        if (pipes & (1u << PIPE_COMBINE)) {
            sx7_pixel_combine_pipe(m, &b->combine, mask);
        }
        if (pipes & (1u << PIPE_TEMP)) {
            if (b->store.fetch) {
                SX7Lanes depth[4] = {in->depth, in->depth, in->depth, in->depth};
                sx7_pixel_write(m->reg[b->store.source], 15, b->store.color ? in->color : depth, mask);
            } else if (b->store.move) {
                if (!sx7_pixel_copy(m, b, live, wanted, mask)) {
                    return false;
                }
            } else if (!sx7_pixel_save(m, b, live, wanted)) {
                return false;
            }
        }
        for (unsigned i = 0; i < 4; ++i) {
            if (!(live & (1u << i))) {
                continue;
            }
            unsigned flow = b->branch.flow;
            if (flow != FLOW_NEXT && !sx7_pixel_condition(m, b, i)) {
                flow = FLOW_NEXT;
            }
            if (flow == FLOW_DISCARD) {
                alive &= ~(1u << i);
            }
            if (flow == FLOW_BRANCH) {
                at[i] = b->target;
            } else if (b->stop || flow == FLOW_END) {
                running &= ~(1u << i);
            } else {
                at[i] = b->next;
            }
        }
    }
    memcpy(color, m->reg[p->output], 4 * sizeof(*color));
    for (unsigned k = 0; k < 4; ++k) {
        color[k] = sx7_pick(color[k] == color[k], color[k], sx7_lanes(0));
    }
    *kept = alive;
    return true;
}
#endif
