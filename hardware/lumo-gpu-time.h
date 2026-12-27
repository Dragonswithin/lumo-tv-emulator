/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The time that the M60-D1's Mali-400 MP4 takes for a job.
 *
 * The model draws a pass on the host as fast as it can. lumo-gpu-jobs.h then
 * holds back the interrupt until the time from here has passed on the TV's
 * clock, so a guest misses a refresh where the TV would. A host that needs
 * longer delivers late, which the report below counts.
 *
 * gpu_work() adds up what a pass costs from its draws: pixels times bundles
 * of the shader, and bytes of texture. gpu_pixel_ns() gives one core its part
 * of that and adds the tiles that the core stores.
 *
 * The prices come from one program that ran on an M60-D1 in December 2026.
 * Whole pictures of 1920x1080, each finished before the next, medians of 60:
 *  - 0.97 million blended pixels from small textures: 6.55 ms
 *  - a picture-sized upload and a blended layer above it: 9.63 ms
 *  - a shader of three bundles over each of those: 1.09 and 2.72 ms more
 *  - a second pass that first reloads its target's old picture and then draws
 *    the first pass's result: 14.98 and 14.87 ms more
 * The four prices fit these to within a tenth. The measured times include
 * the processor's part of each picture, which the test did not separate. The
 * model adds up arithmetic and memory, although the cores overlap them.
 *
 * Not modeled: tiles that a small triangle touches without covering, texture
 * caches beyond "each texel once", the rate of the vertex shader (a guess, as
 * is the fixed time per job), and other users of the memory bus. */
#ifndef LUMO_GPU_TIME_H
#define LUMO_GPU_TIME_H

#include "lumo-raster.h"

/* Picoseconds with all four cores at work. */
#define GPU_BUNDLE_PS 300.0     /* one shader bundle for one pixel */
#define GPU_TILED_PS  260.0     /* a byte of a texture in the GPU's own layout */
#define GPU_LINEAR_PS 430.0     /* a byte of a texture in plain rows, such as a finished picture */
#define GPU_STORE_PS  690.0     /* a byte of a finished tile */
#define GPU_CORES     4u
#define GPU_JOB_NS    20000u    /* start and end of any job */
#define GPU_VERTEX_NS 40u

/* Report in the host-only page, written by the main loop. */
#define GPU_TIME_PAGE 0x92000u
enum { GPU_TIME_JOBS, GPU_TIME_NS, GPU_TIME_PIXEL_JOBS, GPU_TIME_PIXEL_NS, GPU_TIME_LONGEST,
       GPU_TIME_LATE, GPU_TIME_LATE_MAX, GPU_TIME_WORDS };
#define GPU_LATE_NS   1000000u  /* a later interrupt counts as late */

typedef struct {
    double shade, fetch;        /* picoseconds for the whole pass */
} SX7GpuWork;

static inline double gpu_texture_ps(const SX7Texture *t, double pixels)
{
    /* Each texel comes from memory once, however often it is used. */
    double texels = (double)t->width * t->height * (t->cube ? 6 : 1);
    return (pixels < texels ? pixels : texels) * t->texel_bytes * (t->tiled ? GPU_TILED_PS : GPU_LINEAR_PS);
}

/* The pixels that both triangles of a draw cover, by area, and at most those
 * of the box around them: the scissor can cut a rectangle's halves alike. */
static inline double gpu_pixels(const SX7Pass *pass, const SX7Draw *draw)
{
    double pixels = 0;
    SX7Scissor around = {UINT32_MAX, UINT32_MAX, 0, 0};
    for (unsigned first = 0; first < 6; first += 3) {
        SX7Triangle t;
        if (sx7_triangle_setup(pass, draw, first, &t)) {
            double box = (double)(t.x1 - t.x0) * (t.y1 - t.y0), area = t.area / 2.0;
            pixels += area < box ? area : box;
            around.left = t.x0 < around.left ? t.x0 : around.left;
            around.top = t.y0 < around.top ? t.y0 : around.top;
            around.right = t.x1 > around.right ? t.x1 : around.right;
            around.bottom = t.y1 > around.bottom ? t.y1 : around.bottom;
        }
    }
    double most = pixels ? (double)(around.right - around.left) * (around.bottom - around.top) : 0;
    return pixels < most ? pixels : most;
}

static inline SX7GpuWork gpu_work(const SX7Pass *pass, const SX7Raster *r)
{
    SX7GpuWork w = {0};
    for (unsigned i = 0; i < r->count; ++i) {
        const SX7Draw *draw = &r->draws[i];
        double pixels = gpu_pixels(pass, draw);
        if (draw->fragment == SX7_FS_GENERAL) {
            const SX7GeneralDraw *g = &r->general.draws[draw->general];
            w.shade += pixels * g->program.count * GPU_BUNDLE_PS;
            for (unsigned k = 0; k < SX7_PIXEL_SAMPLERS; ++k) {
                w.fetch += g->program.samplers & 1u << k ? gpu_texture_ps(&g->texture[k], pixels) : 0;
            }
        } else {
            w.shade += pixels * draw->program.bundles * GPU_BUNDLE_PS;
            w.fetch += sx7_textured(draw) ? gpu_texture_ps(&draw->texture, pixels) : 0;
        }
    }
    return w;
}

/* One core computes a quarter as fast as four, but alone it has the whole
 * memory bus. `tiles` of the pass's `all` belong to this job. */
static inline uint64_t gpu_pixel_ns(const SX7GpuWork *w, uint64_t stored, unsigned tiles, unsigned all)
{
    if (!tiles || !all) {
        return GPU_JOB_NS;
    }
    double part = (double)tiles / all, bus = part * GPU_CORES < 1 ? part * GPU_CORES : 1;
    double ps = w->shade * part * GPU_CORES + w->fetch * bus + stored * GPU_STORE_PS / part * bus;
    return GPU_JOB_NS + (uint64_t)(ps / 1000);
}

static inline uint64_t gpu_geometry_ns(unsigned draws)
{
    return GPU_JOB_NS + 4ull * draws * GPU_VERTEX_NS;
}

/* Count a job that took `ns` and whose interrupt came `late` ns after that. */
static inline void gpu_time_report(uint8_t *video, bool pixel, uint64_t ns, uint64_t late)
{
    if (!video) {
        return;
    }
    uint64_t *w = (uint64_t *)(video + GPU_TIME_PAGE);
    w[GPU_TIME_JOBS]++;
    w[GPU_TIME_NS] += ns;
    if (pixel) {
        w[GPU_TIME_PIXEL_JOBS]++;
        w[GPU_TIME_PIXEL_NS] += ns;
    }
    w[GPU_TIME_LONGEST] = ns > w[GPU_TIME_LONGEST] ? ns : w[GPU_TIME_LONGEST];
    w[GPU_TIME_LATE] += late > GPU_LATE_NS;
    w[GPU_TIME_LATE_MAX] = late > w[GPU_TIME_LATE_MAX] ? late : w[GPU_TIME_LATE_MAX];
}

#endif
