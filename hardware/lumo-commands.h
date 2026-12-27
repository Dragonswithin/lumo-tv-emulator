/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Decode one Mali-400 geometry job into the draws of an SX7Raster.
 *
 * sx7_batch pairs a geometry job with the pixel jobs that consume it, and a
 * job that goes on with a frame with the draws that the frame already has.
 * sx7_batch_room and sx7_batch_forget manage the few passes that can wait.
 * sx7_primitives walks the primitive list (PLBU), has lumo-vertex-job.h run
 * the vertex job of each draw and assembles triangles, lines, points and
 * driver-made rectangles into pairs of triangles that lumo-raster.h and
 * lumo-general.h draw later. Command fields follow Mesa Lima's lima_gpu.h,
 * lima_draw.c and lima_blit.c. Any word outside the supported set rejects
 * the whole job and leaves the reason in SX7Raster.stage. */
#ifndef LUMO_COMMANDS_H
#define LUMO_COMMANDS_H

#include "lumo-gpu-time.h"
#include "lumo-multisample.h"
#include "lumo-vertex-job.h"

/* The GP can submit both buffers of a composition and both screen pages
 * before all four PPs finish the first job. The PP stream names the
 * geometry by block address, not by the order of register writes. */
#define SX7_PENDING 4u

/* Far more than the driver writes for a full job. A list that loops ends here. */
#define SX7_COMMAND_LIMIT (32 * SX7_DRAW_LIMIT)

typedef struct {
    SX7Pass pass;
    SX7Raster raster;
    SX7GpuWork work;                  /* set when the pass is drawn */
    uint64_t order;                   /* of the geometry jobs, set by the caller */
} SX7Batch;

/* A place is taken until the pixel jobs are done and, if the geometry job
 * saved its registers, until a later one has gone on with the frame. */
static inline bool sx7_batch_taken(const SX7Batch *batch)
{
    return batch->pass.remaining || batch->raster.held;
}

/* The pass that a job begins or continues. NULL for a geometry job without
 * a free place, for one that goes on with a frame that is not there, and for
 * a pixel job without a pass. The driver writes a list over an old one only
 * when that frame is complete or was given up, so the newer pass always
 * replaces the older one. */
static SX7Batch *sx7_batch(SX7Memory *mem, SX7Batch *queue, uint32_t root,
                          const uint32_t *job, bool pixel)
{
    uint64_t addr = pixel ? job[0] : job[2];
    uint32_t marker, list;
    SX7Batch *available = NULL;
    bool resumes = !pixel && sx7_list_resumes(mem, root, job);
    if (pixel) {
        if ((addr & 7) || !virtual_word(mem, root, addr + 4, &marker) ||
            (marker >> 16) != 0xb800 || !virtual_word(mem, root, addr + 8, &list)) {
            return NULL;
        }
    } else {
        uint32_t table;
        if ((addr & 7) || job[3] - job[2] < 40 || !virtual_word(mem, root, addr + 32, &table) ||
            !virtual_word(mem, root, table, &list) || !list || (list & 31)) {
            return NULL;
        }
    }
    for (unsigned i = 0; i < SX7_PENDING; ++i) {
        SX7Pass *pass = &queue[i].pass;
        if (!sx7_batch_taken(&queue[i])) {
            if (!pixel && !resumes && !available) {
                available = &queue[i];
            }
            continue;
        }
        if (pass->directory != root || (pixel && !pass->remaining)) {
            continue;
        }
        if (!pixel) {
            if (list == pass->lists[0] && (!resumes || queue[i].raster.held)) {
                return &queue[i];
            }
            continue;
        }
        unsigned x = marker & 255, y = (marker >> 8) & 255;
        unsigned block = (y >> pass->step_y) * pass->stride + (x >> pass->step_x);
        if (x < pass->columns && y < pass->rows && block < pass->blocks &&
            list == (0xe0000002 | (pass->lists[block] >> 3)) &&
            (!available || queue[i].order > available->order)) {
            available = &queue[i];
        }
    }
    return available;
}

static inline bool sx7_batch_room(const SX7Batch *queue)
{
    for (unsigned i = 0; i < SX7_PENDING; ++i) {
        if (!sx7_batch_taken(&queue[i])) {
            return true;
        }
    }
    return false;
}

/* Give up the oldest pass. Its application cancelled the frame, or ended
 * before all pixel jobs had started. */
static inline void sx7_batch_forget(SX7Batch *queue)
{
    SX7Batch *oldest = queue;
    for (unsigned i = 1; i < SX7_PENDING; ++i) {
        if (queue[i].order < oldest->order) {
            oldest = &queue[i];
        }
    }
    oldest->pass.remaining = 0;
    oldest->raster.held = false;
}

static bool sx7_flat(const SX7Vertex *vertices, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (vertices[i].position.c[3] != 1) {
            return false;
        }
    }
    return true;
}

/* Decode the render state's shader, uniforms and texture. A program that
 * the expression decoder declines runs in the general rasterizer. One with
 * an opacity that its optimized evaluator cannot take runs as an expression.
 * Samples, written or offset depth and depth images need the general one. */
static bool sx7_fragment(SX7Memory *mem, uint32_t root, const uint32_t state[static 16],
                         SX7General *general, SX7Draw *draw, SX7Stage *stage)
{
    uint32_t constants, raw[SX7_PP_ROWS * 2];
    *stage = SX7_STAGE_STATE;
    if (!sx7_color_state(state, &draw->color, &draw->blend)) {
        return false;
    }
    *stage = SX7_STAGE_SHADER;
    if (sx7_color_general(&draw->color) ||
        !sx7_pp_decode(mem, root, state[9], (state[8] >> 16) & 15, &draw->program)) {
        return sx7_general_state(mem, root, state, general, draw, stage);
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
    }
    if (!sx7_pp_direct(draw->fragment, draw->uniform)) {
        draw->fragment = SX7_FS_PROGRAM;
    }
    *stage = SX7_STAGE_TEXTURE;
    if (!draw->program.coord[0]) {
        return true;
    }
    if (!sx7_texture(mem, root, state[12] & ~15u, &draw->texture)) {
        return false;
    }
    if (draw->texture.format == SX7_TEX_Z24X8) {
        return sx7_general_state(mem, root, state, general, draw, stage);
    }
    return !draw->texture.cube && !(draw->program.lod && draw->texture.unnormalized);
}

enum {
    SX7_POINTS, SX7_LINES, SX7_LINE_LOOP, SX7_LINE_STRIP,
    SX7_TRIANGLES, SX7_TRIANGLE_STRIP, SX7_TRIANGLE_FAN, SX7_RELOAD = 15
};

/* The vertex stream is already based at the minimum index. An indexed
 * draw supplies absolute indices, whereas a draw-arrays command consumes
 * the transformed vertices in order. A subrange can start mid-word. An
 * index outside all ranges rejects the draw. One between two ranges names
 * memory that this draw's vertex job did not write. The hardware takes
 * whatever is there, which the model cannot know. It gives such an index a
 * vertex without a place, so its triangles cover nothing (an assumption) and
 * the rest of the mesh is drawn. */
static bool sx7_elements(SX7Memory *mem, uint32_t root, uint32_t addr, unsigned size,
                         unsigned start, unsigned count, const SX7Ranges *ranges, uint16_t *elements)
{
    if (!count || count > SX7_ELEMENT_LIMIT) {
        return false;
    }
    if (!size) {
        if (count != ranges->vertices) {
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
    const SX7Range *range = ranges->part, *end = range + ranges->parts;
    for (unsigned i = 0; i < count; ++i, offset += size) {
        uint32_t index = ((packed[offset >> 2] >> (8 * (offset & 3))) & mask) - start;
        /* Consecutive indices mostly stay in one range. */
        if (index - range->first >= range->count) {
            for (range = ranges->part; range < end && index - range->first >= range->count; ++range) {
            }
            if (range == end) {
                range = ranges->part;
                if (index < range->first || index >= end[-1].first + end[-1].count) {
                    return false;
                }
                elements[i] = SX7_VERTEX_LIMIT;
                continue;
            }
        }
        elements[i] = range->at + index - range->first;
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
                if (index > SX7_VERTEX_LIMIT) {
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

/* Turn each point or line into a pair of triangles. A line is as wide as
 * `width` pixels across its minor axis, the rule for aliased lines, and
 * a point is a square. Neither has a face to cull or a polygon offset. */
static bool sx7_expand(SX7Raster *r, const SX7Draw *state, unsigned mode, unsigned count, float width)
{
    if (mode > SX7_LINE_STRIP || !count || (mode != SX7_POINTS && count < 2)) {
        return false;
    }
    unsigned step = mode == SX7_LINES ? 2 : 1;
    unsigned items = mode == SX7_LINES ? count / 2 : mode == SX7_LINE_STRIP ? count - 1 : count;
    SX7Draw base = *state;
    base.cull = 0;
    base.color.depth.offset_scale = base.color.depth.offset_units = 0;
    memcpy(base.indices, (const uint16_t[]){0, 1, 2, 0, 2, 3}, sizeof(base.indices));
    for (unsigned i = 0; i < items; ++i) {
        unsigned first = r->elements[i * step], last = first;
        if (mode != SX7_POINTS) {
            last = r->elements[(i * step + 1) % count];
        }
        if (first > SX7_VERTEX_LIMIT || last > SX7_VERTEX_LIMIT || r->count >= SX7_DRAW_LIMIT) {
            return false;
        }
        const SX7Vertex *a = &r->transformed[first], *b = &r->transformed[last];
        float half = 0.5f * (width > 0 ? width : a->size);
        float x = b->position.c[0] - a->position.c[0], y = b->position.c[1] - a->position.c[1];
        if (!(half > 0) || !isfinite(half) || (mode != SX7_POINTS && x == 0 && y == 0)) {
            continue;
        }
        SX7Draw *draw = &r->draws[r->count++];
        *draw = base;
        for (unsigned k = 0; k < 4; ++k) {
            float *p = draw->vertices[k].position.c;
            if (mode == SX7_POINTS) {
                draw->vertices[k] = *a;
                p[0] += k == 1 || k == 2 ? half : -half;
                p[1] += k >= 2 ? half : -half;
            } else {
                draw->vertices[k] = k == 1 || k == 2 ? *b : *a;
                p[fabsf(x) >= fabsf(y)] += k >= 2 ? half : -half;
            }
        }
        draw->sprite = mode == SX7_POINTS;
    }
    return true;
}

/* A rectangle that the driver makes itself has no vertex job. Three
 * corners are already in memory, and the fourth completes it. With texture
 * coordinates it restores the previous image, or the saved depth and
 * stencil, at the start of a frame. Without, it clears the scissor box: the
 * shader returns one and the blend state multiplies that by the clear color. */
static bool sx7_reload(SX7Memory *mem, uint32_t root, uint32_t position, uint32_t indices,
                       const uint32_t *state, SX7Raster *r, SX7Draw *draw)
{
    uint32_t packed;
    unsigned type = state[10] & 7, stride = (state[13] & 31) * 8, width = type ? 2 : 4;
    unsigned varyings = draw->fragment == SX7_FS_GENERAL ? r->general.draws[draw->general].program.varyings :
                        draw->program.varyings;
    if (varyings > 1 || (varyings && (type > 1 || stride < 4 * width)) ||
        !gpu_words(mem, root, indices & ~3u, &packed, 1) || (indices & 3)) {
        return false;
    }
    for (unsigned k = 0; k < 3; ++k) {
        SX7Vertex *v = &draw->vertices[k];
        unsigned index = (packed >> (8 * k)) & 255;
        uint32_t raw[4], coord[4] = {0};
        if (!gpu_words(mem, root, position + 16ULL * index, raw, 4) ||
            (varyings && !gpu_words(mem, root, (state[15] & ~15u) + (uint64_t)stride * index, coord, width))) {
            return false;
        }
        memcpy(v->position.c, raw, sizeof(raw));
        memcpy(v->varying[0].c, coord, sizeof(coord));
        for (unsigned i = 0; i < 4; ++i) {
            if (!isfinite(v->position.c[i]) || !isfinite(v->varying[0].c[i])) {
                return false;
            }
        }
    }
    SX7Vertex *v = draw->vertices;
    v[3] = v[0];
    for (unsigned i = 0; i < 4; ++i) {
        v[3].position.c[i] += v[2].position.c[i] - v[1].position.c[i];
        v[3].varying[0].c[i] += v[2].varying[0].c[i] - v[1].varying[0].c[i];
    }
    memcpy(draw->indices, (const uint16_t[]){0, 1, 2, 0, 2, 3}, sizeof(draw->indices));
    draw->supplied = varyings;
    r->count++;
    return true;
}

/* The registers as the fixed start of the list leaves them, which tile_grid
 * has checked. The heap's bounds come from the job or, in a job that goes on
 * with a frame, from where the first job saved them. The hardware moves the
 * lower bound when it fills tile lists. The model writes none, so it stays. */
static bool sx7_list_registers(SX7Memory *mem, uint32_t root, const uint32_t *gp, bool resumes,
                               uint32_t registers[static SX7_LIST_REGISTERS])
{
    uint32_t start[22];
    unsigned count = resumes ? 11 : 9;
    if (!gpu_words(mem, root, gp[2], start, 2 * count) ||
        (resumes && start[13] != SX7_LIST_LOAD + 4)) {
        return false;
    }
    memset(registers, 0, SX7_LIST_REGISTERS * sizeof(*registers));
    registers[3] = gp[4];
    registers[4] = gp[5];
    for (unsigned i = 0; i < count; ++i) {
        uint32_t value = start[2 * i], op = start[2 * i + 1];
        if (op - SX7_LIST_REGISTER < SX7_LIST_REGISTERS) {
            registers[op - SX7_LIST_REGISTER] = value;
        } else if (op - SX7_LIST_LOAD < SX7_LIST_REGISTERS &&
                   !virtual_word(mem, root, value, &registers[op - SX7_LIST_LOAD])) {
            return false;
        }
    }
    return true;
}

/* A scissor survives until the next scissor word, including across draws.
 * The stock driver can write the state of a draw and then leave the draw
 * out, for example a reload that a later clear makes pointless. The last
 * value before a draw counts, so the next draw replaces that state.
 *
 * The registers of the list keep their values, so an indexed draw may follow
 * another one with new indices only. For a large mesh the driver culls parts
 * and draws the rest as several index ranges over one vertex job. How it
 * writes them is not known from a public source. The model accepts both forms
 * that the commands allow, with the render state repeated or left as it was,
 * and tells them from a new mesh by the place of the positions.
 *
 * A job that saves its list registers leaves `held` set. The job that goes on
 * with that frame adds its draws to those in the batch. */
static bool sx7_primitives(SX7Memory *mem, SX7Pass *pass, SX7Raster *batch,
                           uint32_t root, const uint32_t *gp)
{
    bool resumes = sx7_list_resumes(mem, root, gp), saves = false;
    batch->earlier = batch->count = resumes ? batch->count : 0;
    batch->held = false;
    if (resumes) {
        batch->general.mapped = 0;      /* the pages may have changed since */
    } else {
        sx7_general_reset(&batch->general);
    }
    batch->stage = SX7_STAGE_COMMAND;
    if (!tile_grid(mem, pass, root, gp, true)) {
        return false;
    }
    uint32_t vs = gp[0], pc = gp[2] + (resumes ? 88 : 72), state = 0, position = 0, indices = 0;
    float width = 1;
    SX7Scissor clip = {0, 0, pass->width, pass->height};
    SX7VertexBudget budget = {SX7_VERTEX_LIMIT, SX7_VERTEX_STEPS};
    unsigned index_size = 0, cull = 0;
    SX7Ranges ranges = {.parts = 0};
    uint32_t kept = 0;                  /* positions of the vertices in batch->transformed */
    unsigned supplied = 0;
    batch->transformed[SX7_VERTEX_LIMIT] = (SX7Vertex){ .position = {{NAN, NAN, NAN, NAN}} };
    uint32_t registers[SX7_LIST_REGISTERS];
    if (!sx7_list_registers(mem, root, gp, resumes, registers)) {
        return false;
    }
    bool setup = false, dest = false, arrays = false, end_arrays = false, forced = false, reload = false;
    for (unsigned left = SX7_COMMAND_LIMIT; left; --left) {
        uint32_t pair[2];
        if (!sx7_commands(mem, root, &pc, gp[3], pair, 1)) {
            return false;
        }
        uint32_t value = pair[0], op = pair[1];
        if (op - SX7_LIST_LOAD < SX7_LIST_REGISTERS) {
            if (!virtual_word(mem, root, value, &value)) {
                return false;
            }
            op += SX7_LIST_REGISTER - SX7_LIST_LOAD;    /* from here on as if it was set */
        }
        if (op - SX7_LIST_REGISTER < SX7_LIST_REGISTERS) {
            registers[op - SX7_LIST_REGISTER] = value;
        }
        if (op == 0x50000000 && pc == gp[3]) {
            /* State left after the last draw belongs to an abandoned draw. */
            batch->held = saves && !arrays && !end_arrays && vs == gp[1];
            return !arrays && !end_arrays && vs == gp[1] && (batch->count || saves);
        }
        if (end_arrays) {
            if (op != 0x60000000 || value != 0x10001) {
                return false;
            }
            end_arrays = false;
        } else if (op == 0x60000000 && value == 0x10002 && !arrays) {
            arrays = true;
            setup = false;
            if (kept) {
                state = 0;              /* it belonged to the indexed draw */
            }
            kept = 0;
        } else if (op == 0x1000010b && !(setup && arrays)) {
            /* A non-indexed array and byte indices both encode 0x2200.
             * Their PLBU and VS array semaphores distinguish the two.
             * An unknown setup only fails if drawn. */
            cull = (value >> 17) & 3;
            forced = value & 0x1000;    /* one size for all points or lines */
            reload = value == 0x200;
            value &= ~0x61000u;
            if (value == 0x2200 || reload) {
                index_size = arrays ? 0 : 1;
            } else if (!arrays && (value == 0x2600 || value == 0x2a00)) {
                index_size = value == 0x2600 ? 2 : 4;
            } else {
                index_size = SX7_INDEX_UNKNOWN;
            }
            setup = true;
        } else if (op >> 28 == 8) {
            /* Render state may precede the primitive setup. */
            if (!value || !(op << 4)) {
                return false;
            }
            state = value;
            position = op << 4;
            dest = false;
        } else if (op >= 0x10000105 && op <= 0x10000108) {
            /* Viewport scale and translation are vertex shader constants. */
            if (!isfinite(sx7_float(value))) {
                return false;
            }
        } else if (op == 0x1000010e || op == 0x1000010f) {
            /* The render state repeats the depth range per fragment. */
            if (!isfinite(sx7_float(value))) {
                return false;
            }
        } else if (op == 0x1000010d) {
            width = sx7_float(value);
            if (!(width >= 0) || !isfinite(width)) {
                return false;
            }
        } else if (op == 0x10000102 && !arrays && value) {
            continue;                   /* where the vertex job puts point sizes */
        } else if (op >> 28 == 7) {
            clip.left = ((op & 8191) << 2) | (value >> 30);
            clip.top = value & 32767;
            clip.right = 1 + ((op >> 13) & 32767);
            clip.bottom = 1 + ((value >> 15) & 32767);
        } else if (op == 0x1000010a && !value) {
            continue;
        } else if (op - SX7_LIST_SAVE < SX7_LIST_REGISTERS && !arrays) {
            uint32_t page;
            saves = true;
            if ((value & 3) || !virtual_page(mem, root, value, 5, &page) ||
                !mem->store(mem->opaque, page + (value & 4095), registers[op - SX7_LIST_SAVE], 4)) {
                return false;
            }
        } else if (op == 0xd0000000 && !value && !arrays) {
            continue;                   /* the last command before END in a job that saved */
        } else if (op == 0x10000100 && !arrays && position && position == value) {
            dest = true;
        } else if (op == 0x60000000 && value == 0x10001 && !arrays) {
            continue;
        } else if (op == 0x10000101 && !arrays && value) {
            indices = value;
        } else if (!(op & 0xffc00000)) {
            unsigned mode = (op >> 16) & 31;
            bool indexed = (op >> 21) & 1;
            unsigned count = ((op & 0xffff) << 8) | (value >> 24);
            if (!setup || !state || index_size == SX7_INDEX_UNKNOWN || indexed == arrays ||
                (indexed && (!dest || !indices)) || reload != (mode == SX7_RELOAD) ||
                (reload && (count != 3 || (value & 0xffffff))) ||
                !count || count > SX7_ELEMENT_LIMIT || batch->count == SX7_DRAW_LIMIT) {
                return false;
            }
            SX7Draw *draw = &batch->draws[batch->count];
            memset(draw, 0, sizeof(*draw));
            draw->clip = clip;
            draw->cull = cull;
            uint32_t render[16];
            unsigned type = reload || mode == SX7_POINTS ? 0 : mode < SX7_TRIANGLES ? 1 : 2;
            batch->stage = SX7_STAGE_STATE;
            if (!gpu_words(mem, root, state, render, 16) || ((render[8] >> 10) & 3) != type ||
                !sx7_fragment(mem, root, render, &batch->general, draw, &batch->stage)) {
                return false;
            }
            /* Saved depth and stencil words only go back where they were. */
            bool saved = draw->fragment != SX7_FS_GENERAL && draw->texture.format == SX7_TEX_Z24S8;
            if (saved != draw->color.depth.reload) {
                return false;
            }
            batch->stage = SX7_STAGE_VERTEX;
            if (reload) {
                if (!sx7_reload(mem, root, position, indices, render, batch, draw)) {
                    return false;
                }
                /* The driver copies a subimage with one textured rectangle
                 * and no vertex job. Retain its exact bounds for write-back,
                 * including the portion inside each of the edge tiles. */
                const SX7Vertex *v[4];
                pass->copy = gp[0] == gp[1] && batch->count == 1 && sx7_textured(draw) &&
                             !draw->color.depth.active && sx7_rectangle(draw, v);
                if (pass->copy) {
                    pass->copy_box = sx7_rect_bounds(pass, draw, v);
                }
                batch->stage = SX7_STAGE_COMMAND;
                state = position = indices = kept = 0;
                dest = setup = false;
                continue;
            }
            if (indexed && kept == position && !sx7_vertices_follow(mem, root, vs, gp[1], position)) {
                if (draw->fragment != SX7_FS_GENERAL && draw->program.varyings > supplied) {
                    return false;
                }
                draw->supplied = supplied;
            } else if (!sx7_vertices(mem, root, &vs, gp[1], position, indexed, draw,
                                     batch->transformed, &budget, &ranges)) {
                return false;
            }
            supplied = draw->supplied;
            /* Only the general rasterizer divides varyings by w. */
            if (draw->fragment != SX7_FS_GENERAL && !sx7_flat(batch->transformed, ranges.vertices) &&
                !sx7_general_state(mem, root, render, &batch->general, draw, &batch->stage)) {
                return false;
            }
            batch->stage = SX7_STAGE_TOPOLOGY;
            if (!sx7_elements(mem, root, indices, index_size, value & 0xffffff, count,
                              &ranges, batch->elements) ||
                !(mode < SX7_TRIANGLES ? sx7_expand(batch, draw, mode, count, forced ? width : 0) :
                                         sx7_assemble(batch, draw, mode, count))) {
                return false;
            }
            batch->stage = SX7_STAGE_COMMAND;
            end_arrays = arrays;
            kept = indexed ? position : 0;
            if (arrays) {
                state = position = indices = 0;
                dest = setup = arrays = false;
            }
        } else {
            return false;
        }
    }
    return false;
}
#endif
