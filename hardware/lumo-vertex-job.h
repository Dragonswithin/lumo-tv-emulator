/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Read the command lists of a Mali-400 geometry job and run its vertex jobs.
 *
 * sx7_commands reads the vertex list and the primitive list (PLBU), which
 * the driver chains the same way. sx7_vertices takes the vertex list from one
 * draw to the next: it loads the constants and the program, fetches the
 * attributes, runs lumo-vertex.h for each vertex and keeps the outputs in
 * memory of its own. The model never writes them to guest memory.
 * lumo-commands.h owns the primitive list and turns the vertices into
 * draws. Command fields follow Mesa Lima's lima_gpu.h and lima_draw.c. Chained
 * buffers and split index ranges follow the stock driver's behavior. Any
 * other word fails the job. */
#ifndef LUMO_VERTEX_JOB_H
#define LUMO_VERTEX_JOB_H

#include "lumo-draw.h"

/* The driver stops splitting a draw at this many ranges. */
#define SX7_RANGE_LIMIT 256u

/* The vertices of one draw, packed in the order the job produced them. An
 * index names a vertex by its distance from the lowest index. The driver
 * leaves out runs of eight or more vertices that no index names and starts
 * a new range behind them. Ranges are in ascending order. */
typedef struct {
    uint32_t first;
    uint16_t count, at;
} SX7Range;

typedef struct {
    SX7Range part[SX7_RANGE_LIMIT];
    unsigned parts, vertices;
} SX7Ranges;

/* Where one range reads its attributes and writes its outputs: an address
 * and a format word for each stream. */
typedef struct {
    uint32_t input[32], output[32];
    unsigned inputs, outputs, vertices;
} SX7Streams;

/* What one geometry job may still use: vertices to produce and bundles of
 * vertex programs to run. */
typedef struct {
    unsigned vertices, steps;
} SX7VertexBudget;

/* Each list is a chain of 8 KiB buffers. The last command of a full buffer
 * jumps to the next one, which can lie anywhere and can begin in the middle
 * of a draw. The end address is in the last buffer, so memory between two
 * buffers never counts as commands. The driver never chains two jumps. */
static bool sx7_commands(SX7Memory *mem, uint32_t root, uint32_t *pc, uint32_t end,
                         uint32_t *words, unsigned count)
{
    for (bool jumped = false; count; ) {
        if (*pc == end || !gpu_words(mem, root, *pc, words, 2)) {
            return false;
        }
        if (words[1] != 0xf0000000) {
            *pc += 8;
            words += 2;
            jumped = false;
            --count;
        } else if (jumped) {
            return false;
        } else {
            *pc = words[0];
            jumped = true;
        }
    }
    return true;
}

static bool sx7_attributes(SX7Memory *mem, uint32_t root, uint32_t addr, uint32_t fmt,
                           unsigned index, SX7Vec *value)
{
    /* Lima vertex descriptors pack the component count, format and byte
     * stride. Glyph draws can interleave coordinates with packed colors. */
    enum { F32 = 0, F16 = 3, I16, U16, I8, U8, I8N, U8N, I16N, U16N };
    unsigned count = (fmt & 3) + 1, type = (fmt >> 2) & 511;
    if (type != F32 && (type < F16 || type > U16N)) {
        return false;
    }
    unsigned size = type == F32 ? 4 : (type >= I8 && type <= U8N) ? 1 : 2;
    uint32_t data[4];
    uint64_t at = addr + (uint64_t)index * (fmt >> 11);
    unsigned shift = at & 3, words = (shift + count * size + 3) / 4;
    if ((at & (size - 1)) || words > 4 || !gpu_words(mem, root, at - shift, data, words)) {
        return false;
    }
    *value = (SX7Vec){{0, 0, 0, 1}};
    for (unsigned i = 0; i < count; i++) {
        unsigned raw = sx7_field(data, (shift + i * size) * 8, size * 8);
        if (type == F32 || type == F16) {
            value->c[i] = type == F32 ? sx7_float(raw) : sx7_half(raw);
        } else if (type & 1) {
            value->c[i] = type >= U8N ? raw / (size == 1 ? 255.0f : 65535.0f) : (float)raw;
        } else {
            int sign = 1 << (size * 8 - 1);
            int n = (int)(raw ^ sign) - sign;
            value->c[i] = type >= I8N ? fmaxf(-1.0f, (float)n / (sign - 1)) : (float)n;
        }
    }
    return true;
}

/* Constants and program of a vertex job, from its first two commands. */
static bool sx7_vertex_program(SX7Memory *mem, uint32_t root, const uint32_t *c, SX7VertexProgram *prog)
{
    unsigned constant_bytes = (c[1] >> 12) & 65535, shader_bytes = (c[3] >> 12) & 65535;
    if ((c[1] & 0xf0000fff) != 0x30000000 || (c[3] & 0xf0000fff) != 0x40000000 ||
        (shader_bytes & 15) || (constant_bytes & 15) ||
        shader_bytes > SX7_VS_LIMIT * 16 || constant_bytes > SX7_GP_UNIFORMS * 16) {
        return false;
    }
    prog->length = shader_bytes / 16;
    prog->rows = constant_bytes / 16;
    for (unsigned i = 0; i < prog->length; i++) {
        if (!gpu_words(mem, root, c[2] + 16ULL * i, prog->code[i], 4)) {
            return false;
        }
    }
    for (unsigned i = 0; i < prog->rows; i++) {
        uint32_t raw[4];
        if (!gpu_words(mem, root, c[0] + 16ULL * i, raw, 4)) {
            return false;
        }
        memcpy(prog->uniforms[i].c, raw, sizeof(raw));
    }
    return true;
}

/* Run the program for one range. The descriptors name the memory that the
 * hardware would use for each stream, so the place of the positions gives the
 * first index of the range. */
static bool sx7_vertex_range(SX7Memory *mem, uint32_t root, const SX7VertexProgram *prog,
                             const SX7Streams *s, uint32_t position, SX7Draw *draw,
                             SX7Vertex *vertices, SX7VertexBudget *budget, SX7Ranges *ranges)
{
    /* Position and point size have their own strides and are not fragment
     * interpolators. The other outputs keep their order. */
    const unsigned none = s->outputs;
    unsigned at = none, size = none, order[16], supplied = 0;
    for (unsigned k = 0; k < s->outputs; ++k) {
        if (s->output[2 * k + 1] == 0x8020) {
            at = k;
        } else if (s->output[2 * k + 1] == 0x2021) {
            size = k;
        } else {
            order[supplied++] = k;
        }
    }
    unsigned varyings = draw->fragment == SX7_FS_GENERAL ? 0 : draw->program.varyings;
    if (at == none || supplied > SX7_VARYINGS || varyings > supplied || ranges->parts == SX7_RANGE_LIMIT) {
        return false;
    }
    uint32_t place = s->output[2 * at], first = (place - position) / 16;
    const SX7Range *last = ranges->parts ? &ranges->part[ranges->parts - 1] : NULL;
    if (place < position || ((place - position) & 15) ||
        (last ? first < last->first + last->count : first)) {
        return false;
    }
    for (unsigned i = 0; i < s->vertices; i++) {
        SX7Vec attributes[16] = {0}, varying[16] = {0};
        for (unsigned k = 0; k < s->inputs; k++) {
            if (!sx7_attributes(mem, root, s->input[2 * k], s->input[2 * k + 1], i, &attributes[k])) {
                return false;
            }
        }
        if (!sx7_vertex(prog, attributes, varying, &budget->steps)) {
            return false;
        }
        SX7Vertex *dst = &vertices[ranges->vertices + i];
        *dst = (SX7Vertex){ .position = varying[at], .size = size != none ? varying[size].c[0] : 1 };
        for (unsigned k = 0; k < supplied; k++) {
            dst->varying[k] = varying[order[k]];
        }
    }
    draw->supplied = supplied;
    ranges->part[ranges->parts++] = (SX7Range){first, s->vertices, ranges->vertices};
    ranges->vertices += s->vertices;
    return true;
}

/* Whether the next vertex job of an indexed draw writes its positions to this
 * place. If not, a draw that reads them there shares the vertices of the draw
 * before it. */
static bool sx7_vertices_follow(SX7Memory *mem, uint32_t root, uint32_t vs, uint32_t end, uint32_t position)
{
    uint32_t c[14], output[2];
    if (!sx7_commands(mem, root, &vs, end, c, 7) || c[7] != 0x10000042) {
        return false;
    }
    unsigned outputs = ((c[6] >> 8) & 255) + 1;
    if (c[13] != (0x20000008 | outputs << 17)) {
        return false;
    }
    for (unsigned k = 0; k < outputs; ++k) {
        if (!gpu_words(mem, root, c[12] + 8ULL * k, output, 2)) {
            return false;
        }
        if (output[1] == 0x8020) {
            return output[0] == position;
        }
    }
    return false;
}

/* Run the vertex job of the next draw and leave *vs behind it. Only an
 * indexed draw can have more than one range. *budget counts down what
 * the whole geometry job may still use. */
static bool sx7_vertices(SX7Memory *mem, uint32_t root, uint32_t *vs, uint32_t end, uint32_t position,
                         bool indexed, SX7Draw *draw, SX7Vertex *vertices, SX7VertexBudget *budget,
                         SX7Ranges *ranges)
{
    uint32_t c[10];
    SX7VertexProgram prog;
    SX7Streams s;
    if (!indexed && (!sx7_commands(mem, root, vs, end, c, 2) || c[0] != 0x28000 || c[1] != 0x50000000 ||
                     c[2] != 1 || c[3] != 0x50000000)) {
        return false;
    }
    if (!sx7_commands(mem, root, vs, end, c, 5) || c[5] != 0x10000040 || c[7] != 0x10000042 ||
        (c[6] & 0x00ff00ff) || c[8] != 3 || c[9] != 0x10000041 ||
        !sx7_vertex_program(mem, root, c, &prog)) {
        return false;
    }
    s.inputs = (c[6] >> 24) + 1;
    s.outputs = ((c[6] >> 8) & 255) + 1;
    if (s.inputs > 16 || s.outputs > SX7_VARYINGS + 2 || !sx7_commands(mem, root, vs, end, c, 1)) {
        return false;
    }
    ranges->parts = ranges->vertices = 0;
    do {
        /* Attributes, outputs, vertex count and end of the range. The command
         * after them tells whether another range follows. */
        if (!sx7_commands(mem, root, vs, end, c + 2, 4) || c[1] != (0x20000000 | s.inputs << 17) ||
            c[3] != (0x20000008 | s.outputs << 17) || (c[4] & 0xffffff) != (unsigned)indexed ||
            c[5] > (budget->vertices >> 8) || c[6] || c[7] != 0x60000000 ||
            !gpu_words(mem, root, c[0], s.input, s.inputs * 2) ||
            !gpu_words(mem, root, c[2], s.output, s.outputs * 2)) {
            return false;
        }
        s.vertices = (c[5] << 8) | (c[4] >> 24);
        if (!s.vertices || s.vertices > budget->vertices ||
            !sx7_vertex_range(mem, root, &prog, &s, position, draw, vertices, budget, ranges)) {
            return false;
        }
        budget->vertices -= s.vertices;
        c[0] = c[8];
        c[1] = c[9];
    } while (indexed && c[1] != 0x50000000);
    return c[0] == (indexed ? 0x18000u : 0) && c[1] == 0x50000000;
}
#endif
