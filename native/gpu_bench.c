/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional 1080p Utgard and 2D microbenchmark for the M60-D1 graphics models,
 * independent of the guest and UI. Run it with make gpu-bench.
 * Each case warms up once and verifies the entire result on every run.
 * Hashing, setup, MMU setup and printing are outside the timed interval. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <time.h>
#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#include "../hardware/lumo-multisample.h"
#include "../hardware/lumo-writeback.h"
#include "../hardware/lumo-2d.h"

enum { WIDTH = 1920, HEIGHT = 1080, ROOT = 4096, TABLE = 8192, STREAM = 65536, PP_STREAM = 0x40000,
       TEX = 0x100000, OUT = 0xa00000, SIZE = 20 << 20, RUNS = 8 };
static uint32_t ram[SIZE / 4], pp[256];
static SX7Pass pass;
static SX7Raster raster;

static bool read_word(void *data, uint32_t address, uint32_t *value)
{
    assert(!(address & 3) && address < SIZE);
    *value = ((uint32_t *)data)[address / 4];
    return true;
}

static const uint8_t *read_page(void *data, uint32_t address)
{
    assert(!(address & 4095) && address <= SIZE - 4096);
    return (const uint8_t *)data + address;
}

static uint32_t *write_page(void *data, uint32_t address)
{
    assert(!(address & 4095) && address >= OUT && address <= SIZE - 4096);
    return (uint32_t *)data + address / 4;
}

static bool write_span(void *data, uint32_t address, const uint32_t *pixels, unsigned n)
{
    assert(!(address & 3) && address >= OUT && address < SIZE && n && n <= TILE_PIXELS);
    assert((address & 4095) + 4 * n <= 4096);
    memcpy((uint32_t *)data + address / 4, pixels, n * 4);
    return true;
}

static bool fill(void *data, uint32_t address, uint32_t color, unsigned n)
{
    uint32_t row[16];
    assert(n <= 16);
    for (unsigned i = 0; i < n; ++i) {
        row[i] = color;
    }
    return write_span(data, address, row, n);
}

static void scene(void)
{
    for (unsigned page = 0; page < SIZE / 4096; ++page) {
        ram[ROOT / 4 + page / 1024] = (TABLE + page / 1024 * 4096) | 1;
        ram[TABLE / 4 + page] = page * 4096 | 7;
    }
    pass.width = WIDTH;
    pass.height = HEIGHT;
    pass.stride = pass.columns = WIDTH / 16;
    pass.rows = (HEIGHT + 15) / 16;
    pass.blocks = pass.columns * pass.rows;
    pass.directory = ROOT;
    uint32_t *p = ram + STREAM / 4;
    for (unsigned i = 0; i < pass.blocks; ++i) {
        pass.lists[i] = 0x80000 + i * 32;
        *p++ = 0;
        *p++ = 0xb8000000 | (i % pass.columns) | ((i / pass.columns) << 8);
        *p++ = 0xe0000002 | (pass.lists[i] >> 3);
        *p++ = 0xb0000000;
    }
    *p++ = 0;
    *p = 0xbc000000;
    /* Give each of the four PPs every fourth tile. This deliberately
     * prevents coalescing adjacent tiles from different processors. */
    for (unsigned core = 0; core < 4; ++core) {
        p = ram + (PP_STREAM + core * 65536) / 4;
        for (unsigned i = core; i < pass.blocks; i += 4) {
            memcpy(p, ram + STREAM / 4 + i * 4, 16);
            p += 4;
        }
        *p++ = 0;
        *p = 0xbc000000;
    }
    pp[0] = STREAM;
    pp[10] = WIDTH - 1;
    pp[11] = HEIGHT - 1;
    pp[64] = 2;
    pp[65] = OUT;
    pp[66] = 3;
    pp[69] = WIDTH / 2;
    for (unsigned i = 0; i < WIDTH * (HEIGHT + 8); ++i) {
        ram[TEX / 4 + i] = (i * 5377619u) | 0x80000000u;
    }
    SX7Draw *d = &raster.draws[0];
    raster.count = 1;
    *d = (SX7Draw){.fragment = SX7_FS_SOLID, .indices = {0, 1, 2, 0, 2, 3},
        .clip = {0, 0, WIDTH, HEIGHT}, .uniform = {.5f, .25f, .1f, .65f, 1, 0, 1, 1, 1},
        .texture = {.width = WIDTH, .height = HEIGHT, .pitch = WIDTH, .texel_bytes = 4,
                    .address = TEX, .nearest = true, .min_nearest = true, .wrap = {SX7_EDGE, SX7_EDGE}}};
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        d->vertices[i].position = (SX7Vec){{x * WIDTH, y * HEIGHT, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x, y, 0, 1}};
    }
}

static double milliseconds(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t));
    return t.tv_sec * 1000.0 + t.tv_nsec / 1000000.0;
}

static uint32_t checksum(const uint32_t *pixels, unsigned count)
{
    uint32_t hash = 1234567;
    for (unsigned j = 0; j < count; ++j) {
        hash = (hash ^ pixels[j]) * 16777619u;
    }
    return hash;
}

enum MenuCase { OPAQUE, TRANSLUCENT, STRIP };

/* Rebuild the source and destination outside the measurement so every
 * pass blends the same pixels. The strip uses the stock command geometry
 * and a synthetic 192 x 108 tile just beyond the two full pages. */
static void menu(const char *name, uint32_t mode, enum MenuCase scene, uint32_t expected)
{
    const unsigned count = WIDTH * HEIGHT;
    uint32_t base = SURFACE_ORIGIN / 16, second = base + count / 4;
    unsigned bounds = ((WIDTH - 1) << 16) | (HEIGHT - 1);
    uint32_t regs[64] = {
        [0x24/4] = 0xa8000071, [0x28/4] = 0xcc000000, [0x2c/4] = mode,
        [0x40/4] = bounds, [0x64/4] = bounds, [0x68/4] = second,
        [0x6c/4] = WIDTH, [0x70/4] = 0x84e4e400,
        [0xa8/4] = base, [0xac/4] = WIDTH, [0xb0/4] = 0x80e4e4c0,
        [0xd8/4] = second, [0xdc/4] = WIDTH, [0xe0/4] = 0x80e4e400,
    };
    if (scene == STRIP) {
        regs[0x24/4] = 0xac100071;
        regs[0x34/4] = regs[0x38/4] = regs[0x60/4] = 315;
        regs[0x40/4] = (1919u << 16) | 449;
        regs[0x64/4] = (1919u << 16) | 764;
        regs[0xa0/4] = 0x40000000;
        regs[0xa4/4] = 0x70bf606b;
        regs[0xa8/4] = base + count / 2;
        regs[0xac/4] = 192;
        regs[0xc0/4] = 0xa406b;
        regs[0xc4/4] = (191u << 16) / 1919;
        regs[0xc8/4] = (107u << 16) / 449;
    }
    double total = 0;
    for (unsigned i = 0; i <= RUNS; ++i) {
        for (unsigned j = 0; j < count; ++j) {
            unsigned v = j * 391147999u + 1940759983u;
            ram[j] = mode == 0x89890400 ? 0x80000000 | (v & 0x7f7f7f) : v;
            ram[count + j] = j * 531117u | (scene == OPAQUE ? 0xff000000u : 0);
        }
        if (scene == STRIP) {
            memcpy(ram + 2 * count, ram, 192 * 108 * sizeof(*ram));
        }
        double start = milliseconds();
        assert(blit((uint8_t *)ram, regs));
        double elapsed = milliseconds() - start;
        assert(checksum(ram + count, count) == expected);
        if (i) {
            total += elapsed;
        }
    }
    printf("%-24s %7.3f ms  %08x\n", name, total / RUNS, expected);
}

enum Job { DRAW, WRITE_ONE, WRITE_FOUR = 4 };

static void measure(const char *name, enum Job cores, uint32_t expected)
{
    bool writeback = cores != DRAW;
    SX7Memory mem = {read_word, fill, ram, write_span, read_page, write_page};
    double total = 0;
    bool tiled = writeback && pp[68] == 2;
    unsigned length = tiled ? pass.blocks * 256 : WIDTH * HEIGHT;
    for (unsigned i = 0; i <= RUNS; ++i) {
        pass.remaining = pass.blocks;
        memset(pass.done, 0, sizeof(pass.done));
        if (tiled) {
            memset(ram + OUT / 4, 0x5a, length * 4);
        }
        double start = milliseconds();
        if (writeback) {
            for (unsigned core = 0; core < cores; ++core) {
                pp[0] = cores == WRITE_ONE ? STREAM : PP_STREAM + core * 65536;
                assert(clear_tiles(&mem, &pass, ROOT, pp));
            }
            assert(!pass.remaining);
        } else {
            assert(sx7_render(&mem, &pass, &raster, (uint32_t[7]){[6] = sx7_swap_rb(0xff876543)}));
        }
        double elapsed = milliseconds() - start;
        const uint32_t *pixels = writeback ? ram + OUT / 4 : pass.pixels;
        assert(checksum(pixels, length) == expected);
        if (i) {
            total += elapsed;
        }
    }
    printf("%-24s %7.3f ms  %08x\n", name, total / RUNS, expected);
}

enum Overlay { STRIPS_OVER, STRIPS_KEEP, REDUCED, CROPPED, CLAMPED };

/* Two premultiplied strips or one reduced overlay in a tiled texture.
 * Keep the expression evaluator as the control, including both triangle
 * bounds. Partial background alpha distinguishes the two equations. */
static void overlay(enum Overlay mode)
{
    const char *names[] = {"RGBA over", "RGBA keep alpha", "RGBA minify", "RGBA minify crop", "RGBA clamped edge"};
    bool reduced = mode == REDUCED || mode == CROPPED || mode == CLAMPED;
    SX7Memory mem = {read_word, fill, ram, write_span, read_page, write_page};
    const uint32_t argb = 0x917657dc;
    const uint32_t clear[7] = {[6] = sx7_swap_rb(argb)};
    uint32_t *reference = ram + OUT / 4;
    scene();
    SX7Draw *top = raster.draws, *bottom = top + 1;
    if (reduced) {
        pass.width = 1280;
        pass.height = 720;
        top->texture.min_nearest = false;
        top->texture.width = mode == CROPPED ? 1919 : 1920;
        top->texture.height = mode == CROPPED ? 757 : 756;
        if (mode == CLAMPED) {
            top->texture.width = top->texture.pitch = 512;
            top->texture.height = 724;
            top->texture.nearest = false;
            top->texture.swap = true;
        }
    } else {
        top->texture.height = 540;
    }
    const unsigned size = pass.width * pass.height;
    top->texture.tiled = true;
    top->texture.format = SX7_TEX_RGBA8888;
    /* Include fully transparent and opaque texels as well as every
     * intermediate alpha, with RGB bounded by alpha on all channels. */
    unsigned rows = (top->texture.height + 15) & ~15u;
    for (unsigned i = 0; i < top->texture.pitch * rows; ++i) {
        unsigned a = i & 255;
        uint32_t *texel = ram + TEX / 4 + i;
        *texel = (a << 24) | sx7_mix(0, *texel & 0xffffff, a + (a >> 7));
    }
    top->supplied = top->program.varyings = 1;
    for (unsigned k = 0; k < 2; ++k) {
        top->program.coord[k] = sx7_pp_emit(&top->program, PP_VARYING, k, 0);
    }
    for (unsigned k = 0; k < 4; ++k) {
        top->program.color[k] = sx7_pp_emit(&top->program, PP_TEXTURE, k, 0);
    }
    top->fragment = sx7_pp_classify(&top->program);
    assert(top->fragment == SX7_FS_PROGRAM);
    uint32_t state[16] = {[2] = mode == STRIPS_KEEP ? 0xfcb3c2d2 : 0xfc8bc2d2, [3] = 0x3e,
                          [5] = 7, [6] = 7, [8] = 0xf807};
    assert(sx7_color_state(state, &top->color, &top->blend));
    if (mode == CLAMPED) {
        /* Only the first 512 columns of a 1920-wide strip are stored.
         * Round 724 source rows to 483 without shifting sample centers. */
        for (unsigned i = 0; i < 4; ++i) {
            int x = i == 1 || i == 2, y = i >= 2;
            top->vertices[i].position = (SX7Vec){{x * pass.width, 120 + y * 483, 0, 1}};
            top->vertices[i].varying[0] = (SX7Vec){{x * 3.75f, y * 724.5f / 724, 0, 1}};
        }
    } else if (reduced) {
        /* Both draws sample the same global grid. The second has
         * a half-texel shift on each axis from rounding its bounds. */
        unsigned left = mode == CROPPED, height = 504 + left;
        for (unsigned i = 0; i < 4; ++i) {
            int x = i == 1 || i == 2, y = i >= 2;
            top->vertices[i].position = (SX7Vec){{x ? pass.width : left, left + y * height, 0, 1}};
            float u = x ? 1 : .5f * left / top->texture.width;
            float v = y ? 1 : -.5f * left / top->texture.height;
            top->vertices[i].varying[0] = (SX7Vec){{u, v, 0, 1}};
        }
    } else {
        *bottom = *top;
        for (unsigned i = 0; i < 4; ++i) {
            float y = i >= 2;
            top->vertices[i].position.c[1] = y * 180;
            top->vertices[i].varying[0].c[1] = y / 3;
            bottom->vertices[i].position.c[1] = 720 + y * 360;
            bottom->vertices[i].varying[0].c[1] = (1 + 2 * y) / 3;
        }
        raster.count = 2;
    }
    pass.remaining = pass.blocks;
    double triangles = 0, rectangles = 0;
    for (unsigned i = 0; i <= RUNS; ++i) {
        unsigned before = SX7_WORK_LIMIT, after = SX7_WORK_LIMIT;
        double start = milliseconds();
        assert(sx7_map_mips(&mem, &top->texture, ROOT, raster.texture_pages, raster.level_pages));
        for (unsigned j = 0; j < size; ++j) {
            raster.pixels[j] = argb;
        }
        for (unsigned j = 0; j < raster.count; ++j) {
            assert(sx7_triangle(&mem, &pass, &raster, top + j, 0, &before));
            assert(sx7_triangle(&mem, &pass, &raster, top + j, 3, &before));
        }
        double original = milliseconds() - start;
        memcpy(reference, raster.pixels, size * 4);
        start = milliseconds();
        assert(sx7_render_sample(&mem, &pass, &raster, clear, &after));
        double optimized = milliseconds() - start;
        assert(raster.counts.rectangles == raster.count && before == after);
        assert(!memcmp(reference, pass.pixels, size * 4));
        if (i) {
            triangles += original;
            rectangles += optimized;
        }
    }
    printf("%-24s %7.3f ms  %08x  (triangles %7.3f ms)\n", names[mode],
           rectangles / RUNS, checksum(reference, size), triangles / RUNS);
}

int main(void)
{
    scene();
    SX7Draw *d = &raster.draws[0];
    printf("%ux%u   Mean thread CPU time over %u passes and pixel checksums\n", WIDTH, HEIGHT, RUNS);
    measure("Solid", DRAW, 0x6ecfd687);
    d->blend = SX7_OVER;
    measure("Premultiplied over", DRAW, 0x285b6a87);
    d->fragment = SX7_FS_SAMPLE;
    d->blend = SX7_REPLACE;
    measure("Nearest copy", DRAW, 0xea45ca87);
    /* One-to-one ARGB sampling against the initial clear. Keep straight
     * alpha, saturating add and masked writes separate from OVER. */
    uint32_t state[16] = {0, 0, 0xfc8bc412, 0x3e, 0, 7, 7, 0xc00000, 0xf807};
    assert(sx7_color_state(state, &d->color, &d->blend));
    measure("Straight alpha", DRAW, 0x430b6732);
    state[2] = 0xfcbb5ad2;
    assert(sx7_color_state(state, &d->color, &d->blend));
    measure("Additive", DRAW, 0x64012587);
    state[2] = 0x5c3b1ad2;
    state[8] = 0xf806;
    assert(sx7_color_state(state, &d->color, &d->blend));
    measure("Masked alpha test", DRAW, 0x6dbe6ea4);
    d->blend = SX7_REPLACE;
    d->color = (SX7Color){0};
    /* Packed GL uploads have alpha in the low nibble. Use both the
     * one-to-one and the scaled browser paths with an MMU page reader. */
    SX7Texture rgba = d->texture;
    d->texture.format = SX7_TEX_BGRA4444;
    d->texture.texel_bytes = 2;
    d->texture.swap = d->texture.reverse = true;
    measure("Packed 4444", DRAW, 0x3be8b228);
    d->texture.tiled = true;
    d->texture.nearest = d->texture.min_nearest = false;
    d->texture.width = 1440;
    d->texture.height = 900;
    d->blend = SX7_OVER;
    measure("Scaled tiled 4444", DRAW, 0xdaf6171d);
    d->texture = rgba;
    d->texture.nearest = d->texture.min_nearest = false;
    d->texture.tiled = true;
    d->blend = SX7_OVER;
    measure("Tiled over", DRAW, 0xdc6150eb);
    d->uniform[4] = .625f;
    measure("Tiled opacity", DRAW, 0x6ebea223);
    d->blend = SX7_REPLACE;
    d->uniform[4] = 1;
    measure("Tiled bilinear", DRAW, 0xf2895f87);
    measure("Pixel writeback", WRITE_ONE, 0xf2895f87);
    measure("Pixel writeback 4 PP", WRITE_FOUR, 0xf2895f87);
    pp[70] = 4;
    measure("Writeback with R/B swap", WRITE_ONE, 0x94505ee5);
    measure("R/B swap 4 PP", WRITE_FOUR, 0x94505ee5);
    /* A one-to-one tiled read followed by a tiled write reconstructs
     * the original texels. Hash the untouched eight padding rows too. */
    pp[68] = 2;
    pp[69] = pass.columns;
    measure("Tiled R/B writeback", WRITE_ONE, 0x9a7bf361);
    pp[70] = 0;
    measure("Tiled writeback", WRITE_ONE, 0x7eb83e87);
    pp[68] = 0;
    pp[69] = WIDTH / 2;
    d->texture.width = 1440;
    d->texture.height = 900;
    d->blend = SX7_OVER;
    d->uniform[4] = .625f;
    measure("Scaled over", DRAW, 0xfba75488);
    d->fragment = SX7_FS_SAMPLE_CLAMP;
    d->uniform[4] = .05f;
    measure("Clamped", DRAW, 0x6568efca);
    pass.pixels = NULL;
    measure("Clear", WRITE_ONE, 0xcea24687);
    measure("Clear 4 PP", WRITE_FOUR, 0xcea24687);
    /* Repeat the source twice in each direction. One output pixel spans
     * two base texels. Populate mip 1 and 2 in scratch space after the
     * writeback measurements, then compare a single level with a mix. */
    d->fragment = SX7_FS_SAMPLE;
    d->blend = SX7_REPLACE;
    d->uniform[4] = 1;
    d->texture = (SX7Texture){.width = WIDTH, .height = HEIGHT, .pitch = WIDTH, .texel_bytes = 4,
        .tiled = true, .address = TEX, .max_lod = 32, .mip = {OUT, OUT + (3 << 20)}};
    for (unsigned i = 0; i < 4; i++) {
        for (unsigned k = 0; k < 2; ++k) {
            d->vertices[i].varying[0].c[k] *= 2;
        }
    }
    for (unsigned i = 0; i < (4u << 18); i++) {
        ram[OUT / 4 + i] = i * 8867441u ^ (i >> 13);
    }
    measure("Mip level 1", DRAW, 0xbfa30287);
    d->texture.mip_linear = true;
    d->texture.lod_bias = 8;
    measure("Trilinear", DRAW, 0xc547821f);
    /* A small tilted image on a solid 1080p surface, as in the
     * browser spinner. Synthetic pixels and geometry, no captured art. */
    d->fragment = SX7_FS_SOLID;
    d->texture = (SX7Texture){0};
    SX7Draw *icon = &raster.draws[1];
    *icon = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .fragment = SX7_FS_EDGE, .blend = SX7_OVER,
        .clip = {0, 0, WIDTH, HEIGHT}, .uniform = {[6] = 1, 1, .875f},
        .texture = {.width = 128, .height = 128, .pitch = 128, .texel_bytes = 4,
                    .address = TEX, .tiled = true, .wrap = {SX7_EDGE, SX7_EDGE}}};
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        SX7Vertex *v = icon->vertices + i;
        v->position = (SX7Vec){{950 + x * 80 - y * 60, 470 + x * 60 + y * 80, 0, 1}};
        v->varying[0] = (SX7Vec){{100 * x, 100 * (1 - x), 100 * y, 100 * (1 - y)}};
        v->varying[1] = (SX7Vec){{1, 1, 1, 1}};
        v->varying[2] = (SX7Vec){{x, y, 0, 1}};
    }
    raster.count = 2;
    measure("Rotated 128", DRAW, 0x40cd50b7);
    overlay(STRIPS_OVER);
    overlay(STRIPS_KEEP);
    overlay(REDUCED);
    overlay(CROPPED);
    overlay(CLAMPED);
    menu("GE2D premultiplied", 0x89890400, OPAQUE, 0x65835687);
    menu("GE2D opacity", 0x89890780, OPAQUE, 0x777312b3);
    menu("GE2D translucent", 0x89890700, TRANSLUCENT, 0x7f580bd8);
    menu("GE2D scaled strip", 0x89890700, STRIP, 0x21b3ce4a);
}
