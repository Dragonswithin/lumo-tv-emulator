/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Compares the GPU's modeled times with what an M60-D1 took for the same
 * pictures. The draws are those of the program that ran there. Each measured
 * time also holds the processor's work, so the model may stay a little below. */
#include <assert.h>
#include <stdio.h>
#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../hardware/lumo-gpu-time.h"

static SX7Raster raster;
static SX7Pass pass;

/* A rectangle in pixels, as two triangles. A texture without a size is a plain color. */
static void add(double x, double y, double w, double h, unsigned bundles, unsigned tw, unsigned th, bool tiled)
{
    SX7Draw *d = &raster.draws[raster.count++];
    *d = (SX7Draw){.clip = {0, 0, pass.width, pass.height}, .indices = {0, 1, 2, 3, 2, 1},
                   .fragment = tw ? SX7_FS_SAMPLE : SX7_FS_SOLID, .program.bundles = bundles,
                   .texture = {.width = tw, .height = th, .texel_bytes = 4, .tiled = tiled}};
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].position = (SX7Vec){{x + (i & 1) * w, y + (i >> 1) * h, 0, 1}};
    }
}

static void begin(void)
{
    raster.count = 0;
    pass.width = 1920;
    pass.height = 1080;
}

/* Four cores with a quarter of the tiles each, in milliseconds. */
static double picture(void)
{
    SX7GpuWork w = gpu_work(&pass, &raster);
    return gpu_pixel_ns(&w, 1920 * 1080, 2040, 8160) / 1e6;
}

static void near(const char *name, double model, double tv)
{
    printf("%-36s %6.2f ms, TV %6.2f ms\n", name, model, tv);
    assert(model > tv * 0.88 && model < tv * 1.1);
}

static void controls(void)
{
    begin();
    add(0, 630, 1920, 450, 1, 64, 450, true);
    for (unsigned i = 0; i < 6; ++i) {
        add(120 + 280 * i, 856, 256, 64, 1, 64, 64, true);
    }
    add(270, 981, 700, 9, 1, 64, 64, true);
}

static void fading(void)
{
    begin();
    add(0, 0, 1920, 1080, 1, 1920, 1080, true);
    add(0, 0, 1920, 1080, 1, 64, 64, true);
}

int main(void)
{
    controls();
    double one = picture();
    near("controls over a movie", one, 6.55);
    fading();
    double two = picture();
    near("whole screen fading", two, 9.63);
    begin();
    add(0, 0, 1920, 1080, 1, 1920, 1080, false);         /* the reload */
    add(0, 0, 1920, 1080, 2, 1920, 1080, false);
    double again = picture();
    near("controls, second pass", one + again, 21.53);
    near("fading, second pass", two + again, 24.50);

    /* The layer that only computes costs its shader and nothing else. */
    controls();
    add(0, 0, 1920, 1080, 3, 0, 0, false);
    near("controls, converted in the tiles", picture(), 7.64);
    fading();
    add(0, 0, 1920, 1080, 3, 0, 0, false);
    near("fading, converted in the tiles", picture(), 12.35);

    /* One core alone has the bus to itself, but only a quarter of the arithmetic. */
    SX7GpuWork w = {.shade = 1e9, .fetch = 1e9};
    assert(gpu_pixel_ns(&w, 0, 10, 10) == GPU_JOB_NS + 5000000);
    assert(gpu_pixel_ns(&w, 0, 1, 4) == GPU_JOB_NS + 2000000);
    assert(gpu_pixel_ns(&w, 0, 1, 8) == GPU_JOB_NS + 1000000);
    assert(gpu_pixel_ns(&w, 1000, 0, 8) == GPU_JOB_NS);

    /* Outside the target, or outside the scissor, costs nothing. */
    begin();
    add(-500, -500, 400, 400, 1, 64, 64, true);
    add(0, 0, 100, 100, 1, 0, 0, false);
    raster.draws[1].clip.right = 10;
    w = gpu_work(&pass, &raster);
    assert(w.fetch == 0 && w.shade == 10 * 100 * GPU_BUNDLE_PS);

    static uint64_t page[(GPU_TIME_PAGE + 4096) / 8];
    gpu_time_report((uint8_t *)page, true, 5000, 0);
    gpu_time_report((uint8_t *)page, false, 7000, GPU_LATE_NS + 1);
    const uint64_t *t = page + GPU_TIME_PAGE / 8;
    assert(t[GPU_TIME_JOBS] == 2 && t[GPU_TIME_NS] == 12000 && t[GPU_TIME_PIXEL_JOBS] == 1);
    assert(t[GPU_TIME_PIXEL_NS] == 5000 && t[GPU_TIME_LONGEST] == 7000);
    assert(t[GPU_TIME_LATE] == 1 && t[GPU_TIME_LATE_MAX] == GPU_LATE_NS + 1);
    gpu_time_report(NULL, true, 1, 1);
    return 0;
}
