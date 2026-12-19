/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Bounded Mali-400 triangle draws for the SX7A display. Command and texture
 * fields follow Mesa Lima's lima_gpu.h and genxml/common.xml. Accept a
 * complete batch before publishing any tile to the guest framebuffer. */
#ifndef LUMO_RASTER_H
#define LUMO_RASTER_H

#include <float.h>

#include "lumo-tiles.h"
#include "lumo-vertex.h"
#include "lumo-texture.h"
#include "lumo-fragment.h"
#include "lumo-color.h"
#include "lumo-lanes.h"

#define SX7_DRAW_LIMIT 512u
#define SX7_VERTEX_LIMIT (4 * SX7_DRAW_LIMIT)
#define SX7_ELEMENT_LIMIT (6 * SX7_DRAW_LIMIT)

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
    SX7Vec position, varying[3];
} SX7Vertex;

typedef struct {
    unsigned left, top, right, bottom;
} SX7Scissor;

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
} SX7Draw;

typedef struct {
    uint16_t lo, hi;
} SX7Column;

/* A rectangular draw uses one pair of horizontal rows for each of at
 * most two mip images. All cached rows expire at the end of the draw. */
typedef struct {
    SX7Axis cols[TILE_COLS * TILE_WIDTH], rows[TILE_ROWS * TILE_WIDTH];
    SX7Column offsets[TILE_COLS * TILE_WIDTH];
#ifdef __SSE2__
    uint16_t weights[TILE_COLS * TILE_WIDTH];
#endif
    uint32_t filtered[2][TILE_COLS * TILE_WIDTH], mixed[TILE_COLS * TILE_WIDTH];
    int cached[2];
    bool plain, packed4444, point, contiguous, shared_taps;
} SX7RectLevel;

typedef struct {
    SX7Draw draws[SX7_DRAW_LIMIT];
    unsigned count;
    SX7Stage stage;
    SX7DrawCounts counts;
    SX7Vertex transformed[SX7_VERTEX_LIMIT];
    uint16_t elements[SX7_ELEMENT_LIMIT];
    uint32_t pixels[TILE_COUNT * 256];
    uint32_t depth[TILE_COUNT * 256];
    uint32_t texture_pages[SX7_MIP_PAGES];
    const uint8_t *texture_ram[SX7_MIP_PAGES];
    unsigned level_pages[SX7_LEVELS];
    SX7RectLevel levels[2];
    /* Separate from the mip filter rows and from the previous framebuffer. */
    uint32_t fragments[TILE_COLS * TILE_WIDTH];
    uint16_t x_weight[TILE_COLS * TILE_WIDTH], y_weight[TILE_ROWS * TILE_WIDTH];
} SX7Raster;

/* The GP can submit both buffers of a composition and both screen pages
 * before all four PPs finish the first job. The PP stream names the
 * geometry by block address, not by the order of register writes. */
#define SX7_PENDING 4u

typedef struct {
    SX7Pass pass;
    SX7Raster raster;
} SX7Batch;

static SX7Batch *sx7_batch(SX7Memory *mem, SX7Batch *queue, uint32_t root,
                          const uint32_t *job, bool pixel)
{
    uint64_t addr = pixel ? job[0] : job[2];
    uint32_t marker, list;
    SX7Batch *available = NULL;
    if (pixel) {
        if ((addr & 7) || !virtual_word(mem, root, addr + 4, &marker) ||
            (marker >> 16) != 0xb800 || !virtual_word(mem, root, addr + 8, &list)) {
            return NULL;
        }
    } else {
        uint32_t table;
        if ((addr & 7) || job[3] < addr + 40 || !virtual_word(mem, root, addr + 32, &table) ||
            !virtual_word(mem, root, table, &list) || !list || (list & 31)) {
            return NULL;
        }
    }
    for (unsigned i = 0; i < SX7_PENDING; ++i) {
        SX7Pass *pass = &queue[i].pass;
        if (!pass->remaining) {
            if (!pixel && !available) {
                available = &queue[i];
            }
            continue;
        }
        if (pass->directory != root) {
            continue;
        }
        if (!pixel) {
            /* A GP may reuse an unconsumed list after cancelling a frame.
             * Never replace the data for an in-progress pixel job. */
            if (list == pass->lists[0]) {
                return pass->remaining == pass->columns * pass->rows ? &queue[i] : NULL;
            }
            continue;
        }
        unsigned x = marker & 255, y = (marker >> 8) & 255;
        unsigned block = (y >> pass->step_y) * pass->stride + (x >> pass->step_x);
        if (x < pass->columns && y < pass->rows && block < pass->blocks &&
            list == (0xe0000002 | (pass->lists[block] >> 3))) {
            if (available) {
                return NULL;
            }
            available = &queue[i];
        }
    }
    return available;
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

static bool sx7_vertices(SX7Memory *mem, uint32_t root, uint32_t vs, uint32_t position,
                         bool indexed, unsigned varyings, SX7Vertex *vertices, unsigned *available,
                         unsigned *produced)
{
    uint32_t c[20], input[32], output[32];
    if (!indexed) {
        if (!gpu_words(mem, root, vs, c, 4) || c[0] != 0x28000 || c[1] != 0x50000000 ||
            c[2] != 1 || c[3] != 0x50000000) {
            return false;
        }
        vs += 16;
    }
    if (!gpu_words(mem, root, vs, c, 20) || (c[1] & 0xf0000fff) != 0x30000000 ||
        (c[3] & 0xf0000fff) != 0x40000000 || c[5] != 0x10000040 || c[7] != 0x10000042 ||
        c[8] != 3 || c[9] != 0x10000041 || (c[11] & 0xf001ffff) != 0x20000000 ||
        (c[13] & 0xf001ffff) != 0x20000008 || (c[14] & 0xffffff) != (unsigned)indexed ||
        c[15] > (*available >> 8) || c[16] || c[17] != 0x60000000 ||
        c[18] != (indexed ? 0x18000u : 0) || c[19] != 0x50000000) {
        return false;
    }
    unsigned count = (c[15] << 8) | (c[14] >> 24);
    unsigned na = (c[11] >> 17) & 2047, nv = (c[13] >> 17) & 2047;
    unsigned shader_bytes = (c[3] >> 12) & 65535, constant_bytes = (c[1] >> 12) & 65535;
    if (!count || count > *available || !na || !nv || na > 16 || nv > 4 || varyings >= nv ||
        (shader_bytes & 15) || (constant_bytes & 15) ||
        shader_bytes > SX7_VS_LIMIT * 16 || constant_bytes > SX7_GP_UNIFORMS * 16 ||
        c[6] != (((na - 1) << 24) | ((nv - 1) << 8)) ||
        !gpu_words(mem, root, c[10], input, na * 2) || !gpu_words(mem, root, c[12], output, nv * 2)) {
        return false;
    }
    SX7VertexProgram prog;
    prog.length = shader_bytes / 16;
    prog.rows = constant_bytes / 16;
    for (unsigned i = 0; i < prog.length; i++) {
        if (!gpu_words(mem, root, c[2] + 16ULL * i, prog.code[i], 4)) {
            return false;
        }
    }
    for (unsigned i = 0; i < prog.rows; i++) {
        uint32_t raw[4];
        if (!gpu_words(mem, root, c[0] + 16ULL * i, raw, 4)) {
            return false;
        }
        memcpy(prog.uniforms[i].c, raw, sizeof(raw));
    }
    /* Position has a 16-byte stride and is not a fragment interpolator. */
    if (output[2 * nv - 1] != 0x8020 || output[2 * nv - 2] != position) {
        return false;
    }
    for (unsigned i = 0; i < count; i++) {
        SX7Vec attributes[16] = {0}, varying[16] = {0};
        for (unsigned k = 0; k < na; k++) {
            if (!sx7_attributes(mem, root, input[2 * k], input[2 * k + 1], i, &attributes[k])) {
                return false;
            }
        }
        if (!sx7_vertex(&prog, attributes, varying)) {
            return false;
        }
        SX7Vertex *dst = &vertices[i];
        *dst = (SX7Vertex){ .position = varying[nv - 1] };
        for (unsigned k = 0; k < nv - 1; k++) {
            dst->varying[k] = varying[k];
        }
    }
    *produced = count;
    *available -= count;
    return true;
}

static bool sx7_fragment(SX7Memory *mem, uint32_t root, uint32_t rsw, SX7Draw *draw, SX7Stage *stage)
{
    uint32_t state[16], constants, raw[SX7_PP_ROWS * 2];
    *stage = SX7_STAGE_STATE;
    if (!gpu_words(mem, root, rsw, state, 16) ||
        !sx7_color_state(state, &draw->color, &draw->blend)) {
        return false;
    }
    *stage = SX7_STAGE_SHADER;
    if (!sx7_pp_decode(mem, root, state[9], (state[8] >> 16) & 15, &draw->program)) {
        return false;
    }
    draw->fragment = sx7_pp_classify(&draw->program);
    *stage = SX7_STAGE_UNIFORMS;
    /* The uniform table encodes log2 of the number of eight-byte rows. */
    unsigned rows = draw->program.rows;
    if (rows && ((1u << (state[11] & 15)) < rows ||
                 !virtual_word(mem, root, state[11] & ~15u, &constants) ||
                 !gpu_words(mem, root, constants, raw, 2 * rows))) {
        return false;
    }
    for (unsigned i = 0; i < rows * 4; i++) {
        draw->uniform[i] = sx7_half(raw[i >> 1] >> (16 * (i & 1)));
        if (!isfinite(draw->uniform[i])) {
            return false;
        }
    }
    *stage = SX7_STAGE_TEXTURE;
    return !draw->program.coord[0] ||
           (sx7_texture(mem, root, state[12] & ~15u, &draw->texture) &&
            !(draw->program.lod && draw->texture.unnormalized));
}

/* The driver chains 8 KiB VS command buffers with JUMP. The GP end
 * address is in the last buffer. The gap between buffers can be large
 * and can contain other mappings. Never walk that gap as commands. */
static bool sx7_vs_next(SX7Memory *mem, uint32_t root, uint32_t *cursor, uint32_t end, unsigned bytes)
{
    uint32_t pair[2], pc = *cursor;
    if (pc == end || !gpu_words(mem, root, pc, pair, 2)) {
        return false;
    }
    if (pair[1] == 0xf0000000) {
        if (!pair[0] || (pair[0] & 7) || pair[0] == pc) {
            return false;
        }
        pc = pair[0];
    }
    /* Allow one jump per draw. A second jump will fail VS validation.
     * The draw limit bounds the entire walk, including cyclic lists. */
    if (pc > UINT32_MAX - bytes || (end >= pc && end - pc < bytes)) {
        return false;
    }
    *cursor = pc;
    return true;
}

enum { SX7_TRIANGLES = 4, SX7_TRIANGLE_STRIP = 5, SX7_TRIANGLE_FAN = 6 };

/* The vertex stream is already based at the minimum index. An indexed
 * draw supplies absolute indices, whereas a draw-arrays command consumes
 * the transformed vertices in order. A subrange can start mid-word. */
static bool sx7_elements(SX7Memory *mem, uint32_t root, uint32_t addr, unsigned size,
                         unsigned start, unsigned count, unsigned vertices, uint16_t *elements)
{
    if (!count || count > SX7_ELEMENT_LIMIT || vertices > SX7_VERTEX_LIMIT) {
        return false;
    }
    if (!size) {
        if (count != vertices) {
            return false;
        }
        for (unsigned i = 0; i < count; ++i) {
            elements[i] = i;
        }
        return true;
    }
    if (!addr || (size != 1 && size != 2 && size != 4) || (addr & (size - 1))) {
        return false;
    }
    unsigned offset = addr & 3, words = (offset + size * count + 3) / 4;
    uint32_t packed[SX7_ELEMENT_LIMIT];
    if (!gpu_words(mem, root, addr & ~3u, packed, words)) {
        return false;
    }
    uint32_t mask = UINT32_MAX >> (32 - size * 8);
    for (unsigned i = 0; i < count; ++i, offset += size) {
        uint32_t index = (packed[offset >> 2] >> (8 * (offset & 3))) & mask;
        if (index < start || index - start >= vertices) {
            return false;
        }
        elements[i] = index - start;
    }
    return true;
}

/* Keep two consecutive triangles together only if they fit in four
 * vertex slots. A single triangle gets a degenerate second triangle.
 * The rectangle path still verifies coverage and the shared diagonal. */
static bool sx7_assemble(SX7Raster *r, const SX7Draw *state, unsigned mode, unsigned count)
{
    if (mode < SX7_TRIANGLES || mode > SX7_TRIANGLE_FAN || count < 3 ||
        count > SX7_ELEMENT_LIMIT || (mode == SX7_TRIANGLES && count % 3)) {
        return false;
    }
    unsigned triangles = mode == SX7_TRIANGLES ? count / 3 : count - 2;
    const uint16_t *list = r->elements;
    for (unsigned i = 0; i < triangles; ) {
        if (r->count >= SX7_DRAW_LIMIT) {
            return false;
        }
        SX7Draw *draw = &r->draws[r->count++];
        if (draw != state) {
            *draw = *state;
        }
        uint16_t unique[4], local[6] = {0};
        unsigned used = 0;
        for (unsigned pair = 0; pair < 2 && i < triangles; ++pair) {
            unsigned a = mode == SX7_TRIANGLES ? 3 * i : i;
            unsigned flip = mode == SX7_TRIANGLE_STRIP && (i & 1);
            unsigned refs[] = {mode == SX7_TRIANGLE_FAN ? 0 : a + flip, a + 1 - flip, a + 2};
            unsigned n = used, k;
            for (k = 0; k < 3; ++k) {
                uint16_t index = list[refs[k]];
                if (index >= SX7_VERTEX_LIMIT) {
                    return false;
                }
                unsigned slot = 0;
                while (slot < n && unique[slot] != index) {
                    ++slot;
                }
                if (slot == 4) {
                    break;
                }
                if (slot == n) {
                    unique[n++] = index;
                }
                local[pair * 3 + k] = slot;
            }
            if (k != 3) {
                memset(local + 3, 0, 3 * sizeof(*local));
                break;
            }
            used = n;
            ++i;
        }
        memcpy(draw->indices, local, sizeof(local));
        for (unsigned j = 0; j < 4; ++j) {
            draw->vertices[j] = r->transformed[unique[j < used ? j : 0]];
        }
    }
    return true;
}

/* A scissor survives until the next scissor word, including across draws. */
static bool sx7_primitives(SX7Memory *mem, SX7Pass *pass, SX7Raster *batch,
                           uint32_t root, const uint32_t *gp)
{
    batch->count = 0;
    batch->stage = SX7_STAGE_COMMAND;
    if (!tile_grid(mem, pass, root, gp, true) || gp[3] - gp[2] > SX7_DRAW_LIMIT * 256) {
        return false;
    }
    uint32_t vs = gp[0], state = 0, position = 0, indices = 0;
    SX7Scissor clip = {0, 0, pass->width, pass->height};
    unsigned available = SX7_VERTEX_LIMIT, index_size = 0, cull = 0;
    bool setup = false, dest = false, arrays = false, end_arrays = false;
    for (uint32_t pc = gp[2] + 72; pc < gp[3] - 8; pc += 8) {
        uint32_t pair[2];
        if (!gpu_words(mem, root, pc, pair, 2)) {
            return false;
        }
        uint32_t value = pair[0], op = pair[1];
        if (end_arrays) {
            if (op != 0x60000000 || value != 0x10001) {
                return false;
            }
            end_arrays = false;
        } else if (op == 0x60000000 && value == 0x10002 && !setup && !arrays) {
            arrays = true;
        } else if (op == 0x1000010b && !setup) {
            /* A non-indexed array and byte indices both encode 0x2200.
             * Their PLBU and VS array semaphores distinguish the two. */
            cull = (value >> 17) & 3;
            value &= ~0x60000u;
            if (value == 0x2200) {
                index_size = arrays ? 0 : 1;
            } else if (!arrays && (value == 0x2600 || value == 0x2a00)) {
                index_size = value == 0x2600 ? 2 : 4;
            } else {
                return false;
            }
            setup = true;
        } else if (op >> 28 == 8) {
            if (!setup || state || !value || !(op << 4)) {
                return false;
            }
            state = value;
            position = op << 4;
        } else if (op >= 0x10000105 && op <= 0x10000108) {
            /* Viewport scale and translation are vertex shader constants. */
            if (!isfinite(sx7_float(value))) {
                return false;
            }
        } else if (op >> 28 == 7) {
            clip.left = ((op & 8191) << 2) | (value >> 30);
            clip.top = value & 32767;
            clip.right = 1 + ((op >> 13) & 32767);
            clip.bottom = 1 + ((value >> 15) & 32767);
        } else if (op == 0x1000010a && !value) {
            continue;
        } else if (op == 0x10000100 && !arrays && position && position == value) {
            dest = true;
        } else if (op == 0x60000000 && value == 0x10001 && !arrays) {
            continue;
        } else if (op == 0x10000101 && !arrays && !indices && value) {
            indices = value;
        } else if (!(op & 0xffc00000)) {
            unsigned mode = (op >> 16) & 31;
            bool indexed = (op >> 21) & 1;
            unsigned count = ((op & 0xffff) << 8) | (value >> 24);
            unsigned bytes = indexed ? 80 : 96;
            if (!state || indexed == arrays || (indexed && (!dest || !indices)) ||
                count < 3 || count > SX7_ELEMENT_LIMIT || batch->count == SX7_DRAW_LIMIT ||
                !sx7_vs_next(mem, root, &vs, gp[1], bytes)) {
                return false;
            }
            SX7Draw *draw = &batch->draws[batch->count];
            memset(draw, 0, sizeof(*draw));
            draw->clip = clip;
            draw->cull = cull;
            unsigned vertices;
            if (!sx7_fragment(mem, root, state, draw, &batch->stage)) {
                return false;
            }
            batch->stage = SX7_STAGE_VERTEX;
            if (!sx7_vertices(mem, root, vs, position, indexed, draw->program.varyings,
                              batch->transformed, &available, &vertices)) {
                return false;
            }
            batch->stage = SX7_STAGE_TOPOLOGY;
            if (!sx7_elements(mem, root, indices, index_size, value & 0xffffff, count,
                              vertices, batch->elements) ||
                !sx7_assemble(batch, draw, mode, count)) {
                return false;
            }
            batch->stage = SX7_STAGE_COMMAND;
            vs += bytes;
            end_arrays = arrays;
            state = position = indices = 0;
            dest = setup = arrays = false;
        } else {
            return false;
        }
    }
    return !state && !setup && !indices && !arrays && !end_arrays && vs == gp[1] && batch->count;
}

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

/* Four corners alone do not make a rectangle. Each triangle must have
 * three distinct vertices and the shared edge must be a diagonal. */
static bool sx7_rectangle(const SX7Draw *d, const SX7Vertex *corners[4])
{
    float x0 = d->vertices[0].position.c[0], y0 = d->vertices[0].position.c[1];
    float x1 = x0, y1 = y0;
    for (unsigned i = 0; i < 4; ++i) {
        const float *p = d->vertices[i].position.c;
        if (p[3] != 1 || !isfinite(p[0]) || !isfinite(p[1])) {
            return false;
        }
        x0 = fminf(x0, p[0]);
        x1 = fmaxf(x1, p[0]);
        y0 = fminf(y0, p[1]);
        y1 = fmaxf(y1, p[1]);
    }
    if (x0 >= x1 || y0 >= y1 || !isfinite((x1 - x0) * (y1 - y0))) {
        return false;
    }
    unsigned bits[4], taken = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const float *p = d->vertices[i].position.c;
        unsigned index = (p[0] == x1) | ((p[1] == y1) << 1);
        bits[i] = 1u << index;
        if ((p[0] != x0 && p[0] != x1) || (p[1] != y0 && p[1] != y1) || (taken & bits[i])) {
            return false;
        }
        corners[index] = &d->vertices[i];
        taken |= bits[i];
    }
    const uint16_t *k = d->indices;
    unsigned a = bits[k[0]] | bits[k[1]] | bits[k[2]];
    unsigned b = bits[k[3]] | bits[k[4]] | bits[k[5]];
    return (a | b) == 15 && ((a & b) == 9 || (a & b) == 6);
}

static unsigned sx7_pixel_boundary(float edge, unsigned limit)
{
    /* Pixel centers on a left or top edge are included. Right and bottom
     * edges are exclusive. Clamp before converting negative coordinates. */
    return edge <= 0 ? 0 : edge >= limit ? limit : (unsigned)ceil((double)edge - 0.5);
}

static bool sx7_rect_program(const SX7Draw *d, const SX7Vertex *v[4])
{
    if (d->cull || d->color.depth.active) {
        return false;
    }
    if (d->fragment == SX7_FS_SOLID) {
        return true;
    }
    /* A shader clamp can change the sample footprint partway through
     * a rectangle. Use per-quad derivatives when that affects filtering. */
    if ((d->texture.max_lod || d->texture.nearest != d->texture.min_nearest) &&
        (d->fragment == SX7_FS_EDGE || d->fragment == SX7_FS_SAMPLE_CLAMP)) {
        return false;
    }
    bool solid_edge = d->fragment == SX7_FS_SOLID_EDGE;
    bool edges = solid_edge || d->fragment == SX7_FS_SAMPLE_EDGE || d->fragment == SX7_FS_EDGE;
    if (!edges && d->fragment != SX7_FS_SAMPLE && d->fragment != SX7_FS_SAMPLE_CLAMP &&
        d->fragment != SX7_FS_RGB) {
        return false;
    }
    /* An axis-aligned quad may still have a rotated clip. Every distance
     * in the shader's minimum must depend on at most one coordinate. */
    for (unsigned i = 0; edges && i < 8; ++i) {
        float a = v[0]->varying[i / 4].c[i % 4], b = v[1]->varying[i / 4].c[i % 4];
        float c = v[2]->varying[i / 4].c[i % 4], e = v[3]->varying[i / 4].c[i % 4];
        if (!(a == b && c == e) && !(a == c && b == e)) {
            return false;
        }
        if (solid_edge && !(fabsf(a) <= 0x1p24f && fabsf(e) <= 0x1p24f)) {
            return false;
        }
    }
    if (solid_edge) {
        /* Cover a 4096-pixel target at 1/8192 pixel precision. Scaled
         * differences fit in 26 bits, products in 52 and the subtraction
         * in 53, keeping sx7_edge exact in double. Do not round vertices
         * onto this grid. Other positions use the triangles. */
        for (unsigned i = 0; i < 2; ++i) {
            for (unsigned k = 0; k < 2; ++k) {
                float pos = v[3 * i]->position.c[k] * 8192;
                if (fabsf(pos) > 0x1p25f || pos != truncf(pos)) {
                    return false;
                }
            }
        }
        return true;
    }
    /* Reuse the samples of one axis only if the other axis cannot
     * influence it. Rotations and shears still use the triangles. */
    unsigned uv = edges ? 2 : 0;
    return v[0]->varying[uv].c[0] == v[2]->varying[uv].c[0] &&
           v[1]->varying[uv].c[0] == v[3]->varying[uv].c[0] &&
           v[0]->varying[uv].c[1] == v[1]->varying[uv].c[1] &&
           v[2]->varying[uv].c[1] == v[3]->varying[uv].c[1];
}

/* The saturated minimum commutes with quantizing positive coverage.
 * For a solid fill, only reuse a row if single-precision barycentric
 * rounding cannot change the 0..256 coverage weight. */
static inline bool sx7_rect_weights(uint16_t *out, unsigned start, unsigned end,
                                    const SX7Vertex *v[4], unsigned k, float alpha, bool solid)
{
    double origin = v[0]->position.c[k];
    double length = (double)v[3]->position.c[k] - origin;
    for (unsigned i = start; i < end; ++i) {
        double f = (i + .5 - origin) / length;
        double coverage = 1, upper = 1;
        for (unsigned j = 0; j < 8; ++j) {
            double a = v[0]->varying[j / 4].c[j % 4];
            double b = v[1 << k]->varying[j / 4].c[j % 4];
            double other = v[1 << (1 - k)]->varying[j / 4].c[j % 4];
            if (other == a) {
                double sample = a + (b - a) * f;
                if (solid) {
                    /* Bound the rounded edge weights, products, two
                     * additions and division by area. Use magnitudes
                     * before cancellation, including opposite signs. */
                    double scale = fabs(a) * (1 - f) + fabs(b) * f;
                    double error = 8 * FLT_EPSILON * (1 + scale);
                    upper = fmin(upper, sample + error);
                    sample -= error;
                }
                coverage = fmin(coverage, sample);
            }
        }
        out[i] = sx7_clampf(fmax(coverage, 0) * alpha, 0, 1) * 256 + 0.5f;
        if (solid && out[i] != (unsigned)(sx7_clampf(upper, 0, 1) * 256 + 0.5f)) {
            return false;
        }
    }
    return true;
}

static bool sx7_rect_axis(SX7Axis *out, unsigned start, unsigned end, const SX7Draw *d,
                          const SX7Vertex *v[4], unsigned uv, unsigned k, const SX7Texture *t)
{
    unsigned n = k ? t->height : t->width;
    double p = v[0]->position.c[k], a = v[0]->varying[uv].c[k];
    double slope = (v[3]->varying[uv].c[k] - a) / (v[3]->position.c[k] - p);
    for (unsigned i = start; i < end; ++i) {
        double coord = a + (i + 0.5 - p) * slope;
        if (d->fragment == SX7_FS_SAMPLE_CLAMP) {
            coord = fmax(fmin(coord, d->uniform[6 + k]), d->uniform[4 + k]);
        } else if (d->fragment == SX7_FS_EDGE) {
            coord = sx7_clampf(coord, 0, 1) * d->uniform[6 + k] + d->uniform[4 + k];
        }
        float value = t->unnormalized ? coord : coord * n;
        if (!isfinite(value)) {
            return false;
        }
        out[i] = sx7_axis(value, n, t->wrap[k], t->nearest);
    }
    return true;
}

/* A 32-bit texel never straddles a page. Keep the actual bus page of
 * each neighbour, even for adjacent taps in a noncontiguous mapping. */
static inline uint32_t sx7_argb_at(const SX7Raster *r, unsigned at)
{
    uint32_t pixel;
    memcpy(&pixel, r->texture_ram[at >> 12] + (at & 4095), sizeof(pixel));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    pixel = __builtin_bswap32(pixel);
#endif
    return pixel;
}

static inline unsigned sx7_column(const SX7Texture *t, unsigned col)
{
    return t->tiled ? (col >> 4) * 256 + sx7_texel(col, 0) : col;
}

/* map_level checked halfword alignment, so one texel always fits in
 * its translated page. The next texel may be in a different page. */
static inline uint16_t sx7_half_at(const SX7Raster *r, unsigned at)
{
    const uint8_t *p = r->texture_ram[at >> 12] + (at & 4095);
    return p[0] | ((uint16_t)p[1] << 8);
}

/* For packed GL uploads, byte reversal followed by swapping R and B
 * is exactly a rotation from RGBA to ARGB before nibble expansion. */
static inline uint32_t sx7_4444_at(const SX7Raster *r, unsigned at, bool rotate)
{
    uint16_t p = sx7_half_at(r, at);
    if (rotate) {
        p = (p >> 4) | (p << 12);
    }
    return sx7_unpack(SX7_TEX_BGRA4444, p);
}

#ifdef __SSE2__
/* Preserve both roundings of the scalar pipeline. Every component of
 * a * 256 + (b - a) * weight + 128 is in [128, 65408], so arithmetic
 * modulo 2^16 followed by a logical shift gives the same byte. */
static inline __m128i sx7_blend_lanes(__m128i a, __m128i b, __m128i weight)
{
    __m128i delta = _mm_mullo_epi16(_mm_sub_epi16(b, a), weight);
    __m128i sum = _mm_add_epi16(_mm_slli_epi16(a, 8), delta);
    return _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16(128)), 8);
}

/* Expand the low four packed texels. A byte with one nibble per
 * component becomes two bytes, each multiplied by exactly 17. */
static inline __m128i sx7_unpack_4444(__m128i p, bool rotate)
{
    if (rotate) {
        p = _mm_or_si128(_mm_srli_epi16(p, 4), _mm_slli_epi16(p, 12));
    }
    const __m128i mask = _mm_set1_epi8(15);
    __m128i lo = _mm_and_si128(p, mask);
    __m128i hi = _mm_and_si128(_mm_srli_epi16(p, 4), mask);
    return _mm_mullo_epi16(_mm_unpacklo_epi8(lo, hi), _mm_set1_epi16(17));
}

static inline __m128i sx7_gather_4444(const SX7Raster *r, const SX7Column *cols,
                                      unsigned base, unsigned flip, bool high, bool rotate)
{
    uint16_t a = sx7_half_at(r, base + 2 * ((high ? cols[0].hi : cols[0].lo) ^ flip));
    uint16_t b = sx7_half_at(r, base + 2 * ((high ? cols[1].hi : cols[1].lo) ^ flip));
    uint16_t c = sx7_half_at(r, base + 2 * ((high ? cols[2].hi : cols[2].lo) ^ flip));
    uint16_t d = sx7_half_at(r, base + 2 * ((high ? cols[3].hi : cols[3].lo) ^ flip));
    return sx7_unpack_4444(_mm_set_epi16(0, 0, 0, 0, d, c, b, a), rotate);
}

/* Load both neighbours through the page table before mixing. Adjacent
 * texels may be on different tiles or unrelated physical RAM pages. */
static inline __m128i sx7_row_pair(const SX7Raster *r, const SX7Column *offsets, __m128i w,
                                    unsigned base, unsigned flip)
{
    uint32_t a = sx7_argb_at(r, base + 4 * (offsets[0].lo ^ flip));
    uint32_t b = sx7_argb_at(r, base + 4 * (offsets[1].lo ^ flip));
    uint32_t c = sx7_argb_at(r, base + 4 * (offsets[0].hi ^ flip));
    uint32_t d = sx7_argb_at(r, base + 4 * (offsets[1].hi ^ flip));
    __m128i x = _mm_unpacklo_epi32(_mm_cvtsi32_si128(a), _mm_cvtsi32_si128(b));
    __m128i y = _mm_unpacklo_epi32(_mm_cvtsi32_si128(c), _mm_cvtsi32_si128(d));
    return sx7_blend_lanes(_mm_unpacklo_epi8(x, _mm_setzero_si128()),
                           _mm_unpacklo_epi8(y, _mm_setzero_si128()), w);
}

static inline __m128i sx7_horizontal(__m128i x, __m128i y, __m128i w)
{
    __m128i zero = _mm_setzero_si128();
    __m128i lo = sx7_blend_lanes(_mm_unpacklo_epi8(x, zero), _mm_unpacklo_epi8(y, zero),
                                  _mm_unpacklo_epi32(w, w));
    __m128i hi = sx7_blend_lanes(_mm_unpackhi_epi8(x, zero), _mm_unpackhi_epi8(y, zero),
                                  _mm_unpackhi_epi32(w, w));
    return _mm_packus_epi16(lo, hi);
}

/* Four horizontal samples can share their three interior neighbours.
 * Fetch five texels instead of eight, still translating each independently.
 * The test is made on the actual post-wrap columns before rendering. */
static inline __m128i sx7_shared_taps(const SX7Raster *r, const SX7Column *cols, __m128i w,
                                      unsigned base, unsigned flip, bool packed, bool rotate)
{
    if (packed) {
        uint16_t a = sx7_half_at(r, base + 2 * (cols[0].lo ^ flip));
        uint16_t b = sx7_half_at(r, base + 2 * (cols[1].lo ^ flip));
        uint16_t c = sx7_half_at(r, base + 2 * (cols[2].lo ^ flip));
        uint16_t d = sx7_half_at(r, base + 2 * (cols[3].lo ^ flip));
        uint16_t e = sx7_half_at(r, base + 2 * (cols[3].hi ^ flip));
        __m128i five = _mm_set_epi16(0, 0, 0, e, d, c, b, a);
        return sx7_horizontal(sx7_unpack_4444(five, rotate),
                              sx7_unpack_4444(_mm_srli_si128(five, 2), rotate), w);
    }
    uint32_t a = sx7_argb_at(r, base + 4 * (cols[0].lo ^ flip));
    uint32_t b = sx7_argb_at(r, base + 4 * (cols[1].lo ^ flip));
    uint32_t c = sx7_argb_at(r, base + 4 * (cols[2].lo ^ flip));
    uint32_t d = sx7_argb_at(r, base + 4 * (cols[3].lo ^ flip));
    uint32_t e = sx7_argb_at(r, base + 4 * (cols[3].hi ^ flip));
    __m128i x = _mm_set_epi32(d, c, b, a);
    __m128i y = _mm_or_si128(_mm_srli_si128(x, 4), _mm_slli_si128(_mm_cvtsi32_si128(e), 12));
    return sx7_horizontal(x, y, w);
}
#endif

/* Horizontal filtering is independent of the output row. Retain at
 * most the two rows of the current bilinear footprint, for this draw
 * only. A mirrored, repeated or border tap can reverse the row order. */
static bool sx7_filter_row(SX7Memory *mem, const SX7Texture *t, SX7Raster *r,
                           SX7Scissor clip, const SX7RectLevel *level, unsigned page,
                           int y, uint32_t *row)
{
    const SX7Axis *cols = level->cols;
    if ((level->plain || level->packed4444) && mem->page && y >= 0) {
        const SX7Column *offsets = level->offsets;
        unsigned base = t->tiled ? (y & ~15u) * t->pitch : y * t->pitch;
        unsigned flip = t->tiled ? sx7_texel(0, y) : 0;
        base = (page << 12) + (t->address & 4095) + base * t->texel_bytes;
        unsigned x = clip.left;
#ifdef __SSE2__
        if (!level->point && level->shared_taps) {
            for (; x + 4 <= clip.right; x += 4) {
                __m128i w = _mm_loadl_epi64((const __m128i *)(level->weights + x));
                __m128i v = sx7_shared_taps(r, offsets + x, _mm_unpacklo_epi16(w, w), base,
                                            flip, level->packed4444, t->reverse);
                _mm_storeu_si128((__m128i *)(row + x), v);
            }
        }
#endif
        if (level->packed4444) {
#ifdef __SSE2__
            bool linear = level->point && level->contiguous && !t->tiled;
            for (; x + 4 <= clip.right; x += 4) {
                unsigned at = base + 2 * offsets[x].lo;
                __m128i a;
                if (linear && (at & 4095) <= 4096 - 8) {
                    const uint8_t *p = r->texture_ram[at >> 12] + (at & 4095);
                    a = sx7_unpack_4444(_mm_loadl_epi64((const __m128i *)p), t->reverse);
                } else {
                    a = sx7_gather_4444(r, offsets + x, base, flip, false, t->reverse);
                }
                if (!level->point) {
                    __m128i b = sx7_gather_4444(r, offsets + x, base, flip, true, t->reverse);
                    __m128i w = _mm_loadl_epi64((const __m128i *)(level->weights + x));
                    a = sx7_horizontal(a, b, _mm_unpacklo_epi16(w, w));
                }
                _mm_storeu_si128((__m128i *)(row + x), a);
            }
#endif
            for (; x < clip.right; ++x) {
                uint32_t a = sx7_4444_at(r, base + 2 * (offsets[x].lo ^ flip), t->reverse);
                if (cols[x].weight) {
                    uint32_t b = sx7_4444_at(r, base + 2 * (offsets[x].hi ^ flip), t->reverse);
                    a = sx7_mix(a, b, cols[x].weight);
                }
                row[x] = a;
            }
            return true;
        }
#ifdef __SSE2__
        if (!level->point) {
            /* Repeat each of four horizontal weights across its RGBA lanes. */
            for (; x + 4 <= clip.right; x += 4) {
                __m128i w = _mm_loadl_epi64((const __m128i *)(level->weights + x));
                w = _mm_unpacklo_epi16(w, w);
                __m128i a = sx7_row_pair(r, offsets + x, _mm_unpacklo_epi32(w, w), base, flip);
                __m128i b = sx7_row_pair(r, offsets + x + 2, _mm_unpackhi_epi32(w, w), base, flip);
                _mm_storeu_si128((__m128i *)(row + x), _mm_packus_epi16(a, b));
            }
        }
#endif
        for (; x < clip.right; ++x) {
            uint32_t a = sx7_argb_at(r, base + 4 * (offsets[x].lo ^ flip));
            if (cols[x].weight) {
                uint32_t b = sx7_argb_at(r, base + 4 * (offsets[x].hi ^ flip));
                a = sx7_mix(a, b, cols[x].weight);
            }
            row[x] = a;
        }
        return true;
    }
    for (unsigned x = clip.left; x < clip.right; ++x) {
        uint32_t a, b;
        if (!sx7_tap(mem, t, r->texture_pages + page, cols[x].lo, y, &a)) {
            return false;
        }
        if (cols[x].weight) {
            if (!sx7_tap(mem, t, r->texture_pages + page, cols[x].hi, y, &b)) {
                return false;
            }
            a = sx7_mix(a, b, cols[x].weight);
        }
        row[x] = a;
    }
    return true;
}

static inline uint32_t sx7_modulate(uint32_t src, uint32_t dst, bool rgb, bool blend, unsigned weight)
{
    if (rgb) {
        return src | 0xff000000;
    }
    if (weight != 256) {
        src = sx7_mix(0, src, weight);
    }
    return blend ? sx7_over(src, dst) : src;
}

#ifdef __SSE2__
static inline void sx7_store_lanes(uint32_t *dst, __m128i lo, __m128i hi, bool blend)
{
    if (blend) {
        __m128i d = _mm_loadu_si128((const __m128i *)dst);
        lo = sx7a_add_over(lo, _mm_unpacklo_epi8(d, _mm_setzero_si128()));
        hi = sx7a_add_over(hi, _mm_unpackhi_epi8(d, _mm_setzero_si128()));
    }
    _mm_storeu_si128((__m128i *)dst, _mm_packus_epi16(lo, hi));
}

/* Four consecutive, aligned columns of a Mali U-interleaved texture
 * occupy two 64-bit pairs. Column bit 1 selects byte address bit 4.
 * A 64-byte aligned texture keeps both pairs in the same mapped page.
 * Odd rows reverse the pixels within each pair. */
static inline void sx7_tiled_span(const SX7Raster *r, uint32_t *dst, const SX7Column *cols,
                                  unsigned base, unsigned flip, unsigned x, unsigned end,
                                  unsigned opacity, bool blend)
{
    while (x < end && (cols[x].lo & 5)) {
        uint32_t src = sx7_argb_at(r, base + 4 * (cols[x].lo ^ flip));
        dst[x] = sx7_modulate(src, blend ? dst[x] : 0, false, blend, opacity);
        ++x;
    }
    const __m128i zero = _mm_setzero_si128(), alpha = _mm_set1_epi16(opacity);
    for (; x + 4 <= end; x += 4) {
        unsigned at = base + 4 * (cols[x].lo ^ (flip & ~1u));
        const uint8_t *page = r->texture_ram[at >> 12];
        unsigned offset = at & 4095;
        __m128i a = _mm_loadl_epi64((const __m128i *)(page + offset));
        __m128i b = _mm_loadl_epi64((const __m128i *)(page + (offset ^ 16)));
        __m128i pixels = _mm_unpacklo_epi64(a, b);
        if (flip & 1) {
            pixels = _mm_shuffle_epi32(pixels, _MM_SHUFFLE(2, 3, 0, 1));
        }
        if (opacity == 256 && !blend) {
            _mm_storeu_si128((__m128i *)(dst + x), pixels);
            continue;
        }
        __m128i lo = _mm_unpacklo_epi8(pixels, zero), hi = _mm_unpackhi_epi8(pixels, zero);
        if (opacity != 256) {
            lo = sx7_blend_lanes(zero, lo, alpha);
            hi = sx7_blend_lanes(zero, hi, alpha);
        }
        sx7_store_lanes(dst + x, lo, hi, blend);
    }
    for (; x < end; ++x) {
        uint32_t src = sx7_argb_at(r, base + 4 * (cols[x].lo ^ flip));
        dst[x] = sx7_modulate(src, blend ? dst[x] : 0, false, blend, opacity);
    }
}
#endif

/* Contiguous rows after horizontal sampling. A null second row means
 * a point sample. Keep the same rounding and saturation at short tails. */
static inline void sx7_shade_span(uint32_t *dst, const uint32_t *top, const uint32_t *bottom,
                                  unsigned n, unsigned yweight, unsigned opacity, bool blend)
{
    unsigned i = 0;
    if (!yweight && opacity == 256 && !blend) {
        memcpy(dst, top, n * sizeof(*dst));
        return;
    }
#ifdef __SSE2__
    const __m128i zero = _mm_setzero_si128();
    const __m128i weight = _mm_set1_epi16(yweight);
    const __m128i alpha = _mm_set1_epi16(opacity);
    for (; i + 4 <= n; i += 4) {
        __m128i a = _mm_loadu_si128((const __m128i *)(top + i));
        __m128i lo = _mm_unpacklo_epi8(a, zero), hi = _mm_unpackhi_epi8(a, zero);
        if (yweight) {
            __m128i b = _mm_loadu_si128((const __m128i *)(bottom + i));
            lo = sx7_blend_lanes(lo, _mm_unpacklo_epi8(b, zero), weight);
            hi = sx7_blend_lanes(hi, _mm_unpackhi_epi8(b, zero), weight);
        }
        if (opacity != 256) {
            lo = sx7_blend_lanes(zero, lo, alpha);
            hi = sx7_blend_lanes(zero, hi, alpha);
        }
        sx7_store_lanes(dst + i, lo, hi, blend);
    }
#endif
    for (; i < n; ++i) {
        uint32_t src = yweight ? sx7_mix(top[i], bottom[i], yweight) : top[i];
        dst[i] = sx7_modulate(src, blend ? dst[i] : 0, false, blend, opacity);
    }
}

static bool sx7_prepare_rect_level(SX7RectLevel *level, const SX7Texture *t,
                                   const SX7Draw *d, const SX7Vertex *v[4], unsigned uv,
                                   SX7Scissor clip)
{
    if (!sx7_rect_axis(level->cols, clip.left, clip.right, d, v, uv, 0, t) ||
        !sx7_rect_axis(level->rows, clip.top, clip.bottom, d, v, uv, 1, t)) {
        return false;
    }
    /* Both layouts can reuse the column portion of the address.
     * The within-tile bit spread is linear under XOR. */
    const SX7Axis *cols = level->cols;
    bool plain = t->texel_bytes == 4 && !t->reverse && !t->swap && !t->opaque;
    bool packed4444 = t->texel_bytes == 2 && t->format == SX7_TEX_BGRA4444 &&
                      t->reverse == t->swap && !t->opaque;
    bool point = true;
    bool contiguous = true;
    bool shared = true;
    for (unsigned x = clip.left; (plain || packed4444) && x < clip.right; ++x) {
        unsigned col = cols[x].lo, other = cols[x].weight ? (unsigned)cols[x].hi : col;
        if (col >= t->width || other >= t->width) {
            plain = packed4444 = false;
            break;
        }
#ifdef __SSE2__
        level->weights[x] = cols[x].weight;
        if ((x - clip.left) % 4 && cols[x - 1].weight && cols[x - 1].hi != (int)col) {
            shared = false;
        }
#endif
        point &= !cols[x].weight;
        contiguous &= col == (unsigned)cols[clip.left].lo + x - clip.left;
        level->offsets[x] = (SX7Column){sx7_column(t, col), sx7_column(t, other)};
    }
    level->point = point;
    level->plain = plain;
    level->packed4444 = packed4444;
    level->contiguous = contiguous;
    level->shared_taps = shared;
    level->cached[0] = level->cached[1] = -2;
    return true;
}

typedef struct {
    const uint32_t *top, *bottom;
    unsigned weight;
} SX7Line;

static bool sx7_rect_line(SX7Memory *mem, SX7Raster *r, const SX7Sampler *s, unsigned i,
                          SX7Scissor clip, unsigned y, SX7Line *line)
{
    SX7RectLevel *level = &r->levels[i];
    SX7Axis axis = level->rows[y];
    int *cached = level->cached;
    unsigned lo = cached[1] == axis.lo || (cached[0] != axis.lo && cached[0] == axis.hi);
    for (unsigned j = 0; j <= (axis.weight != 0); ++j) {
        unsigned slot = lo ^ j;
        int row = j ? axis.hi : axis.lo;
        if (cached[slot] != row) {
            if (!sx7_filter_row(mem, &s->level[i], r, clip, level, s->page[i],
                                row, level->filtered[slot])) {
                return false;
            }
            cached[slot] = row;
        }
    }
    *line = (SX7Line){level->filtered[lo], level->filtered[lo ^ 1], axis.weight};
    return true;
}

/* One row of fragments. Only premultiplied OVER can be folded into
 * the sampler. Other equations need the original destination and the
 * fully shaded color, including coverage, for the alpha test. */
static bool sx7_sample_row(SX7Memory *mem, SX7Raster *r, const SX7Draw *d,
                           const SX7Sampler *sampler, SX7Scissor clip, unsigned y,
                           unsigned weight, uint32_t *dst)
{
    const SX7Texture *t = &sampler->level[0];
    bool rgb = d->fragment == SX7_FS_RGB;
    bool edges = d->fragment == SX7_FS_SAMPLE_EDGE || d->fragment == SX7_FS_EDGE;
    bool over = d->blend == SX7_OVER;
    SX7RectLevel *first = &r->levels[0];
    const SX7Column *offsets = first->offsets;
    bool packed = first->plain && mem->page;
    bool contiguous = !edges && !rgb && first->contiguous;
    SX7Axis axis = first->rows[y];
    if (!sampler->weight && first->plain && first->point && !axis.weight && axis.lo >= 0) {
        unsigned row = axis.lo;
        unsigned base = t->tiled ? (row & ~15u) * t->pitch : row * t->pitch;
        unsigned flip = t->tiled ? sx7_texel(0, row) : 0;
        base = (sampler->page[0] << 12) + (t->address & 4095) + base * 4;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        /* Mapped guest pages can be physically disjoint. A span
         * ends at either the scissor or the next page boundary. */
        if (packed && contiguous && !t->tiled) {
            unsigned at = base + 4 * offsets[clip.left].lo;
            unsigned x = clip.left;
            while (x < clip.right) {
                const uint8_t *page = r->texture_ram[at >> 12];
                unsigned offset = at & 4095, n = (4096 - offset) / 4;
                n = n < clip.right - x ? n : clip.right - x;
                sx7_shade_span(dst + x, (const uint32_t *)(page + offset), NULL, n, 0, weight, over);
                at += n * 4;
                x += n;
            }
            return true;
        }
#ifdef __SSE2__
        if (packed && contiguous && t->tiled && !(base & 63)) {
            sx7_tiled_span(r, dst, offsets, base, flip, clip.left, clip.right, weight, over);
            return true;
        }
#endif
#else
        (void)contiguous;
#endif
        for (unsigned x = clip.left; x < clip.right; ++x) {
            uint32_t src;
            unsigned at = base + 4 * (offsets[x].lo ^ flip);
            if (packed) {
                src = sx7_argb_at(r, at);
            } else if (!mem->word(mem->opaque, r->texture_pages[at >> 12] + (at & 4095), &src)) {
                return false;
            }
            unsigned w = !edges ? weight : r->x_weight[x] < r->y_weight[y] ?
                         r->x_weight[x] : r->y_weight[y];
            dst[x] = sx7_modulate(src, over ? dst[x] : 0, rgb, over, w);
        }
        return true;
    }
    SX7Line line;
    if (!sx7_rect_line(mem, r, sampler, 0, clip, y, &line)) {
        return false;
    }
    unsigned left = clip.left, n = clip.right - left;
    if (sampler->weight) {
        /* First filter each image in its own texel grid. Blend the
         * levels before applying coverage, opacity or the framebuffer. */
        SX7Line next;
        if (!sx7_rect_line(mem, r, sampler, 1, clip, y, &next)) {
            return false;
        }
        sx7_shade_span(first->mixed + left, line.top + left, line.bottom + left,
                       n, line.weight, 256, false);
        sx7_shade_span(r->levels[1].mixed + left, next.top + left, next.bottom + left,
                       n, next.weight, 256, false);
        line = (SX7Line){first->mixed, r->levels[1].mixed, sampler->weight};
    }
    if (!edges && !rgb) {
        sx7_shade_span(dst + left, line.top + left, line.bottom + left,
                       n, line.weight, weight, over);
        return true;
    }
    for (unsigned x = left; x < clip.right; ++x) {
        uint32_t src = line.top[x];
        if (line.weight) {
            src = sx7_mix(src, line.bottom[x], line.weight);
        }
        unsigned w = !edges ? weight : r->x_weight[x] < r->y_weight[y] ?
                     r->x_weight[x] : r->y_weight[y];
        dst[x] = sx7_modulate(src, over ? dst[x] : 0, rgb, over, w);
    }
    return true;
}

static bool sx7_rect_texture(SX7Memory *mem, const SX7Pass *pass, SX7Raster *r,
                             const SX7Draw *d, const SX7Vertex *v[4], SX7Scissor clip)
{
    const SX7Texture *t = &d->texture;
    bool edges = d->fragment == SX7_FS_SAMPLE_EDGE || d->fragment == SX7_FS_EDGE;
    unsigned uv = edges ? 2 : 0;
    /* These coordinates are affine and axis-aligned. The same derivatives
     * apply to the entire rectangle, even for a cropped or flipped image. */
    double footprint2 = 0;
    if (t->max_lod || t->min_nearest != t->nearest) {
        for (unsigned k = 0; k < 2; ++k) {
            double extent = (double)v[3]->varying[uv].c[k] - v[0]->varying[uv].c[k];
            double scale = t->unnormalized ? 1 : k ? t->height : t->width;
            double delta = extent * scale / ((double)v[3]->position.c[k] - v[0]->position.c[k]);
            if (!isfinite(delta)) {
                return false;
            }
            footprint2 = fmax(footprint2, delta * delta);
        }
    }
    SX7Sampler sampler;
    if (!sx7_select_lod(t, footprint2, r->level_pages, &sampler)) {
        return false;
    }
    for (unsigned i = 0; i <= (sampler.weight != 0); ++i) {
        if (!sx7_prepare_rect_level(&r->levels[i], &sampler.level[i], d, v, uv, clip)) {
            return false;
        }
    }
    bool rgb = d->fragment == SX7_FS_RGB;
    bool mapped = d->fragment == SX7_FS_SAMPLE_CLAMP || d->fragment == SX7_FS_EDGE;
    float alpha = rgb ? 1 : d->uniform[mapped ? 8 : 4];
    unsigned weight = (unsigned)(sx7_clampf(alpha, 0, 1) * 256 + 0.5f);
    if (edges) {
        sx7_rect_weights(r->x_weight, clip.left, clip.right, v, 0, alpha, false);
        sx7_rect_weights(r->y_weight, clip.top, clip.bottom, v, 1, alpha, false);
    }
    for (unsigned y = clip.top; y < clip.bottom; ++y) {
        uint32_t *dst = r->pixels + y * pass->width;
        uint32_t *row = d->blend == SX7_COMBINE ? r->fragments : dst;
        if (!sx7_sample_row(mem, r, d, &sampler, clip, y, weight, row)) {
            return false;
        }
        if (d->blend == SX7_COMBINE) {
            sx7_combine_span(&d->color, dst + clip.left, row + clip.left, clip.right - clip.left);
        }
    }
    return true;
}

static SX7Scissor sx7_rect_bounds(const SX7Pass *pass, const SX7Draw *d, const SX7Vertex *v[4])
{
    unsigned x0 = sx7_pixel_boundary(v[0]->position.c[0], pass->width);
    unsigned y0 = sx7_pixel_boundary(v[0]->position.c[1], pass->height);
    unsigned x1 = sx7_pixel_boundary(v[3]->position.c[0], pass->width);
    unsigned y1 = sx7_pixel_boundary(v[3]->position.c[1], pass->height);
    x0 = x0 < d->clip.left ? d->clip.left : x0;
    y0 = y0 < d->clip.top ? d->clip.top : y0;
    x1 = x1 > d->clip.right ? d->clip.right : x1;
    y1 = y1 > d->clip.bottom ? d->clip.bottom : y1;
    return (SX7Scissor){x0, y0, x1, y1};
}

static bool sx7_rect_draw(SX7Memory *mem, const SX7Pass *pass, SX7Raster *r, const SX7Draw *d,
                          const SX7Vertex *v[4], SX7Scissor clip, unsigned *budget)
{
    unsigned x0 = clip.left, y0 = clip.top, x1 = clip.right, y1 = clip.bottom;
    if (x0 >= x1 || y0 >= y1) {
        return true;
    }
    unsigned pixels = (x1 - x0) * (y1 - y0);
    unsigned cost = d->texture.max_lod && d->texture.mip_linear ? 2 : 1;
    if (pixels > *budget / cost) {
        return false;
    }
    *budget -= pixels * cost;
    if (d->fragment == SX7_FS_SOLID_EDGE) {
        uint32_t color = sx7_solid(d->uniform);
        unsigned previous = 257;
        for (unsigned y = y0; y < y1; ++y) {
            /* Only source colors repeat. Each destination row must
             * still undergo its own alpha test, blend and color mask. */
            unsigned weight = r->y_weight[y];
            if (weight != previous) {
                for (unsigned x = x0; x < x1; ++x) {
                    unsigned w = r->x_weight[x] < weight ? r->x_weight[x] : weight;
                    r->fragments[x] = sx7_mix(0, color, w);
                }
                previous = weight;
            }
            uint32_t *dst = r->pixels + y * pass->width + x0;
            if (d->blend == SX7_COMBINE) {
                sx7_combine_span(&d->color, dst, r->fragments + x0, x1 - x0);
            } else {
                sx7_shade_span(dst, r->fragments + x0, NULL, x1 - x0, 0, 256, d->blend == SX7_OVER);
            }
        }
        return true;
    }
    if (d->fragment != SX7_FS_SOLID) {
        return sx7_rect_texture(mem, pass, r, d, v, clip);
    }
    uint32_t color = sx7_solid(d->uniform);
    if (d->blend == SX7_COMBINE) {
        for (unsigned x = x0; x < x1; ++x) {
            r->fragments[x] = color;
        }
        for (unsigned y = y0; y < y1; ++y) {
            sx7_combine_span(&d->color, r->pixels + y * pass->width + x0, r->fragments + x0, x1 - x0);
        }
        return true;
    }
    bool blend = d->blend == SX7_OVER && (color >> 24) != 255;
    for (unsigned y = y0; y < y1; ++y) {
        uint32_t *dst = r->pixels + y * pass->width;
        if (blend) {
            unsigned x = x0;
#ifdef __SSE2__
            __m128i src = _mm_unpacklo_epi8(_mm_set1_epi32(color), _mm_setzero_si128());
            for (; x + 4 <= x1; x += 4) {
                sx7_store_lanes(dst + x, src, src, true);
            }
#endif
            for (; x < x1; ++x) {
                dst[x] = sx7_over(color, dst[x]);
            }
        } else {
            for (unsigned x = x0; x < x1; ++x) {
                dst[x] = color;
            }
        }
    }
    return true;
}

static bool sx7_textured(const SX7Draw *d)
{
    return d->fragment == SX7_FS_SAMPLE || d->fragment == SX7_FS_EDGE ||
           d->fragment == SX7_FS_SAMPLE_EDGE || d->fragment == SX7_FS_SAMPLE_CLAMP ||
           d->fragment == SX7_FS_RGB || d->fragment == SX7_FS_MASK ||
           (d->fragment == SX7_FS_PROGRAM && d->program.coord[0]);
}

static void sx7_interpolate(SX7Vec *out, unsigned count, const SX7Vertex *a,
                            const SX7Vertex *b, const SX7Vertex *c,
                            float fa, float fb, float fc, float area)
{
    for (unsigned n = 0; n < count; ++n) {
        for (unsigned k = 0; k < 4; ++k) {
            out[n].c[k] = (a->varying[n].c[k] * fa + b->varying[n].c[k] * fb +
                           c->varying[n].c[k] * fc) / area;
        }
    }
}

static void sx7_uv(const SX7Draw *d, const SX7Vertex *a, const SX7Vertex *b,
                   const SX7Vertex *c, float fa, float fb, float fc, float area, float uv[2])
{
    bool transform = d->fragment == SX7_FS_EDGE;
    unsigned slot = (transform || d->fragment == SX7_FS_SAMPLE_EDGE) ? 2 :
                    d->fragment == SX7_FS_MASK ? 1 : 0;
    for (unsigned k = 0; k < 2; ++k) {
        uv[k] = (a->varying[slot].c[k] * fa + b->varying[slot].c[k] * fb +
                 c->varying[slot].c[k] * fc) / area;
        if (transform) {
            uv[k] = sx7_clampf(uv[k], 0, 1) * d->uniform[6 + k] + d->uniform[4 + k];
        } else if (d->fragment == SX7_FS_SAMPLE_CLAMP) {
            uv[k] = fmaxf(fminf(uv[k], d->uniform[6 + k]), d->uniform[4 + k]);
        }
    }
}

/* Estimate the sampling footprint from a 2x2 fragment quad. A
 * covered lane has neighbours even at an edge or outside the scissor.
 * Plain affine coordinates have constant gradients across the triangle. */
static bool sx7_quad_filter(const SX7Draw *d, const SX7Vertex *a, const SX7Vertex *b,
                            const SX7Vertex *c, float area, unsigned x, unsigned y,
                            const unsigned *offsets, SX7Sampler *sampler)
{
    const SX7Texture *t = &d->texture;
    float uv[3][2];
    double footprint2 = 0;
    for (unsigned i = 0; i < 3; ++i) {
        float px = (x & ~1u) + (i == 1) + 0.5f, py = (y & ~1u) + (i == 2) + 0.5f;
        float fa = sx7_edge(b->position.c, c->position.c, px, py);
        float fb = sx7_edge(c->position.c, a->position.c, px, py);
        float fc = sx7_edge(a->position.c, b->position.c, px, py);
        if (d->fragment == SX7_FS_PROGRAM) {
            SX7Vec varying[3];
            sx7_interpolate(varying, d->program.varyings, a, b, c, fa, fb, fc, area);
            if (!sx7_pp_run(NULL, &d->program, varying, d->uniform, NULL, NULL, true, uv[i])) {
                return false;
            }
        } else {
            sx7_uv(d, a, b, c, fa, fb, fc, area, uv[i]);
        }
        if (i) {
            double u = ((double)uv[i][0] - uv[0][0]) * (t->unnormalized ? 1 : t->width);
            double v = ((double)uv[i][1] - uv[0][1]) * (t->unnormalized ? 1 : t->height);
            double span = u * u + v * v;
            if (!isfinite(span)) {
                return false;
            }
            if (span > footprint2) {
                footprint2 = span;
            }
        }
    }
    if (d->program.lod) {
        sampler->implicit_lod = sx7_implicit_lod(footprint2);
        return true;
    }
    return sx7_select_lod(t, footprint2, offsets, sampler);
}

/* The antialiased edge programs interpolate two four-component distance
 * vectors, then clamp the smallest distance to [0,1]. Preserve the
 * order of all three products and the division for each component. */
static inline float sx7_edge_coverage(const SX7Vertex *a, const SX7Vertex *b, const SX7Vertex *c,
                                      float fa, float fb, float fc, float area)
{
#ifdef __SSE2__
    __m128 av = _mm_set1_ps(fa), bv = _mm_set1_ps(fb), cv = _mm_set1_ps(fc);
    __m128 cover = _mm_set1_ps(1);
    for (unsigned i = 0; i < 2; i++) {
        __m128 va = _mm_mul_ps(_mm_loadu_ps(a->varying[i].c), av);
        __m128 vb = _mm_mul_ps(_mm_loadu_ps(b->varying[i].c), bv);
        __m128 vc = _mm_mul_ps(_mm_loadu_ps(c->varying[i].c), cv);
        __m128 sum = _mm_add_ps(_mm_add_ps(va, vb), vc);
        /* MINPS returns its second operand on an unordered comparison. */
        cover = _mm_min_ps(_mm_div_ps(sum, _mm_set1_ps(area)), cover);
    }
    cover = _mm_min_ps(cover, _mm_movehl_ps(cover, cover));
    cover = _mm_min_ss(cover, _mm_shuffle_ps(cover, cover, 0x55));
    return _mm_cvtss_f32(_mm_max_ss(cover, _mm_setzero_ps()));
#else
    float cover = 1;
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned k = 0; k < 4; ++k) {
            float d = (a->varying[i].c[k] * fa + b->varying[i].c[k] * fb +
                       c->varying[i].c[k] * fc) / area;
            cover = fminf(d, cover);
        }
    }
    return fmaxf(cover, 0);
#endif
}

static bool sx7_triangle(SX7Memory *mem, const SX7Pass *pass, SX7Raster *r,
                         const SX7Draw *draw, unsigned first, unsigned *budget)
{
    const SX7Vertex *a = &draw->vertices[draw->indices[first]];
    const SX7Vertex *b = &draw->vertices[draw->indices[first + 1]];
    const SX7Vertex *c = &draw->vertices[draw->indices[first + 2]];
    float area = sx7_edge(a->position.c, b->position.c, c->position.c[0], c->position.c[1]);
    if (!isfinite(area)) {
        return false;
    }
    /* Screen coordinates grow down the target. The PLBU culls clockwise
     * faces with bit 17 and counterclockwise faces with bit 18. Determine
     * facing before the edge coverage code normalizes the orientation. */
    bool ccw = area < 0;
    if (area == 0 || (draw->cull & (ccw ? 2 : 1))) {
        return true;
    }
    if (area < 0) {
        const SX7Vertex *temp = b;
        b = c;
        c = temp;
        area = -area;
    }
    const float *p = a->position.c, *q = b->position.c, *s = c->position.c;
    if (p[3] != 1 || q[3] != 1 || s[3] != 1) {
        return false;
    }
    const SX7Depth *depth = &draw->color.depth;
    if (depth->active && (!isfinite(p[2]) || !isfinite(q[2]) || !isfinite(s[2]))) {
        return false;
    }
    unsigned x0 = fmaxf(draw->clip.left, fminf(pass->width, fminf(p[0], fminf(q[0], s[0]))));
    unsigned y0 = fmaxf(draw->clip.top, fminf(pass->height, fminf(p[1], fminf(q[1], s[1]))));
    unsigned x1 = fmaxf(0, fminf(pass->width, fminf(draw->clip.right, ceilf(fmaxf(p[0], fmaxf(q[0], s[0]))))));
    unsigned y1 = fmaxf(0, fminf(pass->height, fminf(draw->clip.bottom, ceilf(fmaxf(p[1], fmaxf(q[1], s[1]))))));
    if (x1 <= x0 || y1 <= y0) {
        return true;
    }
    unsigned pixels = (x1 - x0) * (y1 - y0);
    unsigned cost = draw->fragment == SX7_FS_PROGRAM ? 1 + draw->program.length / 8 : 1;
    cost += depth->active;
    const SX7Texture *t = &draw->texture;
    SX7Sampler sampler = { .level = { *t }, .offsets = r->level_pages };
    bool gradients = !draw->program.explicit_lod &&
                     (t->max_lod || t->nearest != t->min_nearest) && sx7_textured(draw);
    cost += draw->program.lod != 0;
    if (t->max_lod && t->mip_linear) {
        cost++;
    }
    bool variable = gradients && (draw->fragment == SX7_FS_PROGRAM ||
                    draw->fragment == SX7_FS_SAMPLE_CLAMP || draw->fragment == SX7_FS_EDGE);
    if (variable) {
        cost *= 3;
    }
    if (pixels > *budget / cost) {
        return false;
    }
    *budget -= pixels * cost;
    const float *u = draw->uniform;
    uint32_t solid = sx7_solid(u);
    bool initial = gradients;
    for (unsigned y = y0; y < y1; y++) {
        unsigned last_quad = ~0u;
        for (unsigned x = x0; x < x1; x++) {
            float fa = sx7_edge(q, s, x + 0.5f, y + 0.5f);
            float fb = sx7_edge(s, p, x + 0.5f, y + 0.5f);
            float fc = sx7_edge(p, q, x + 0.5f, y + 0.5f);
            if (!sx7_inside(fa, q, s) || !sx7_inside(fb, s, p) || !sx7_inside(fc, p, q)) {
                continue;
            }
            if (initial || (variable && last_quad != x / 2)) {
                if (!sx7_quad_filter(draw, a, b, c, area, x, y, r->level_pages, &sampler)) {
                    return false;
                }
                last_quad = x / 2;
                initial = false;
            }
            uint32_t src = solid;
            if (draw->fragment == SX7_FS_PROGRAM) {
                SX7Vec varying[3];
                float color[4];
                sx7_interpolate(varying, draw->program.varyings, a, b, c, fa, fb, fc, area);
                if (!sx7_pp_eval(mem, &draw->program, varying, u, &sampler,
                                 r->texture_pages, color)) {
                    return false;
                }
                src = sx7_solid(color);
            } else if (draw->fragment != SX7_FS_SOLID) {
                bool transform = draw->fragment == SX7_FS_EDGE;
                bool clamp = draw->fragment == SX7_FS_SAMPLE_CLAMP;
                bool mask = draw->fragment == SX7_FS_MASK;
                bool edge = transform || draw->fragment == SX7_FS_SOLID_EDGE ||
                            draw->fragment == SX7_FS_SAMPLE_EDGE;
                float alpha = edge ? sx7_edge_coverage(a, b, c, fa, fb, fc, area) : 1;
                if (draw->fragment != SX7_FS_SOLID_EDGE) {
                    float uv[2];
                    sx7_uv(draw, a, b, c, fa, fb, fc, area, uv);
                    if (!sx7_sample_lod(mem, &sampler, r->texture_pages, uv[0], uv[1], &src)) {
                        return false;
                    }
                    if (mask) {
                        float weight = (src >> 24) / 255.0f / area;
                        src = 0;
                        for (unsigned k = 0; k < 4; k++) {
                            float tint = a->varying[0].c[k] * fa + b->varying[0].c[k] * fb +
                                         c->varying[0].c[k] * fc;
                            src |= sx7_unorm(tint * weight) << (k == 3 ? 24 : (2 - k) * 8);
                        }
                    } else if (draw->fragment == SX7_FS_RGB) {
                        src |= 0xff000000;
                    } else {
                        alpha *= (transform || clamp) ? u[8] : u[4];
                    }
                }
                if (alpha != 1) {
                    src = sx7_mix(0, src, (unsigned)(sx7_clampf(alpha, 0, 1) * 256 + 0.5f));
                }
            }
            if (depth->active) {
                if (!sx7_compare(draw->color.compare, src >> 24, draw->color.ref)) {
                    continue;
                }
                /* Window-space Z is affine. Use the same 16x16 swizzle as
                 * the output tile so fragment and PP addressing agree. */
                double z = ((double)p[2] * fa + (double)q[2] * fb + (double)s[2] * fc) / area;
                uint32_t value = z <= 0 ? 0 : z >= 1 ? 0xffffff : (uint32_t)(z * 0xffffff + 0.5);
                unsigned tile = (y / 16) * ((pass->width + 15) / 16) + x / 16;
                if (!sx7_depth_test(depth, ccw, value, r->depth + tile * 256 + sx7_texel(x, y))) {
                    continue;
                }
            }
            uint32_t *dst = r->pixels + y * pass->width + x;
            *dst = draw->blend == SX7_OVER ? sx7_over(src, *dst) :
                   draw->blend == SX7_COMBINE ? sx7_combine(&draw->color, src, *dst) : src;
        }
    }
    return true;
}

static bool sx7_render(SX7Memory *mem, SX7Pass *pass, SX7Raster *r, const uint32_t pp[static 7])
{
    unsigned budget = 64 * 1024 * 1024;
    r->counts = (SX7DrawCounts){0};
    uint32_t clear = pp[6];
    bool depth = false;
    pass->pixels = NULL;
    pass->depth_pixels = NULL;
    if (!pass->remaining || !pass->width || !pass->height || !r->count || r->count > SX7_DRAW_LIMIT ||
        pass->width > TILE_COLS * 16 || pass->height > TILE_ROWS * 16) {
        return false;
    }
    /* Reuse translations for a run of glyphs from the same atlas. Never
     * carry a page mapping into another job or cache guest pixel values. */
    const SX7Texture *mapped = NULL;
    for (unsigned i = 0; i < r->count; i++) {
        SX7Draw *draw = &r->draws[i];
        if (draw->color.depth.active && !depth) {
            if ((pp[4] >> 24) || (pp[5] >> 8)) {
                return false;
            }
            /* Keep Z/S local even if the job omits the depth writeback.
             * Round up the edges to fill the entire last physical tile. */
            unsigned tiles = ((pass->width + 15) / 16) * ((pass->height + 15) / 16);
            for (unsigned k = 0; k < tiles * 256; ++k) {
                r->depth[k] = pp[4] | (pp[5] << 24);
            }
            depth = true;
        }
        for (unsigned j = 0; j < 6; ++j) {
            if (draw->indices[j] >= 4) {
                return false;
            }
        }
        if (sx7_textured(draw)) {
            const SX7Texture *t = &draw->texture;
            if (!mapped || t->max_lod || mapped->max_lod ||
                mapped->address != t->address || mapped->pitch != t->pitch ||
                mapped->height != t->height || mapped->tiled != t->tiled ||
                mapped->texel_bytes != t->texel_bytes || mapped->width != t->width) {
                unsigned pages = sx7_map_mips(mem, t, pass->directory, r->texture_pages, r->level_pages);
                if (!pages) {
                    return false;
                }
                for (unsigned j = 0; mem->page && j < pages; ++j) {
                    r->texture_ram[j] = mem->page(mem->opaque, r->texture_pages[j]);
                    if (!r->texture_ram[j]) {
                        return false;
                    }
                }
                mapped = t;
            }
        } else if (draw->fragment != SX7_FS_SOLID && draw->fragment != SX7_FS_SOLID_EDGE &&
                   draw->fragment != SX7_FS_PROGRAM) {
            return false;
        }
        const SX7Vertex *v[4];
        bool rect = sx7_rectangle(draw, v) && sx7_rect_program(draw, v);
        SX7Scissor clip = {0};
        if (rect) {
            clip = sx7_rect_bounds(pass, draw, v);
            if (draw->fragment == SX7_FS_SOLID_EDGE) {
                rect = sx7_rect_weights(r->x_weight, clip.left, clip.right, v, 0, 1, true) &&
                       sx7_rect_weights(r->y_weight, clip.top, clip.bottom, v, 1, 1, true);
            }
        }
        r->counts.rectangles += rect;
        r->counts.triangles += !rect;
        r->counts.combined_rectangles += rect && draw->blend == SX7_COMBINE;
        r->counts.general_programs += draw->fragment == SX7_FS_PROGRAM;
        if (!i) {
            /* The browser often starts with a full-screen solid quad.
             * Combine it with the initial clear once, after validating
             * the scissor, triangle coverage and blend mode. */
            bool full = rect && draw->fragment == SX7_FS_SOLID &&
                        !draw->clip.left && !draw->clip.top &&
                        draw->clip.right >= pass->width && draw->clip.bottom >= pass->height &&
                        v[0]->position.c[0] <= 0.5f && v[0]->position.c[1] <= 0.5f &&
                        v[3]->position.c[0] > pass->width - 0.5f &&
                        v[3]->position.c[1] > pass->height - 0.5f;
            unsigned size = pass->width * pass->height;
            if (full) {
                uint32_t color = sx7_solid(draw->uniform);
                clear = draw->blend == SX7_OVER ? sx7_over(color, clear) :
                        draw->blend == SX7_COMBINE ? sx7_combine(&draw->color, color, clear) : color;
                budget -= size;
            }
            for (unsigned k = 0; k < size; ++k) {
                r->pixels[k] = clear;
            }
            if (full) {
                continue;
            }
        }
        if (rect) {
            if (!sx7_rect_draw(mem, pass, r, draw, v, clip, &budget)) {
                return false;
            }
        } else if (!sx7_triangle(mem, pass, r, draw, 0, &budget) ||
                   !sx7_triangle(mem, pass, r, draw, 3, &budget)) {
            return false;
        }
    }
    pass->pixels = r->pixels;
    pass->depth_pixels = depth ? r->depth : NULL;
    return true;
}
#endif
