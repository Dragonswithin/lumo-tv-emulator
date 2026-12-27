/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic Mali-400 batches for the specialized renderer in
 * hardware/lumo-raster.h and the parts it draws with: vertex programs and
 * element streams, the pairing of geometry and pixel jobs, texture formats
 * and mip levels, blending, depth and stencil, and the shader expressions
 * that hardware/lumo-fragment.h decodes. Page tables, command lists and
 * shaders live in a small RAM of the test. No firmware or panel needed. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#include "../hardware/lumo-commands.h"
#include "../hardware/lumo-writeback.h"

enum { ROOT = 4096, TABLE = 8192, TEX = 12288 };
static uint32_t ram[24576 / 4];
static SX7Raster raster;
static SX7Pass pass;

static bool read_word(void *opaque, uint32_t p, uint32_t *value)
{
    assert(opaque == ram);
    if (p >= sizeof(ram) || p % 4) {
        return false;
    }
    *value = ram[p / 4];
    return true;
}

static bool write_word(void *opaque, uint32_t p, uint32_t color, unsigned count)
{
    assert(opaque == ram && p >= TEX && p + count * 4 <= sizeof(ram));
    for (unsigned i = 0; i < count; i++) {
        ram[p / 4 + i] = color;
    }
    return true;
}

static bool write_span(void *opaque, uint32_t p, const uint32_t *src, unsigned count)
{
    assert(opaque == ram && p >= TEX && p + count * 4 <= sizeof(ram));
    assert(!(p & 3) && count && count <= TILE_PIXELS && (p & 4095) + 4 * count <= 4096);
    memcpy(ram + p / 4, src, 4 * count);
    return true;
}

static const uint8_t *read_page(void *opaque, uint32_t address)
{
    assert(!(address & 4095) && opaque == ram);
    return address <= sizeof(ram) - 4096 ? (const uint8_t *)ram + address : NULL;
}

static SX7Memory mem = {read_word, write_word, ram, write_span, read_page, NULL};

static void set(uint32_t *code, unsigned start, unsigned n, unsigned value)
{
    assert(n <= 16 && value < (1u << n));
    for (unsigned i = 0; i < n; i++, start++) {
        unsigned mask = 1u << (start & 31);
        code[start >> 5] = (code[start >> 5] & ~mask) | ((value >> i & 1) ? mask : 0);
    }
    assert(sx7_field(code, start - n, n) == value);
}

static bool render(uint32_t argb)
{
    const uint32_t pp[7] = {[6] = sx7_swap_rb(argb)};
    return sx7_render(&mem, &pass, &raster, pp);
}

static void vertex(void)
{
    SX7VertexProgram program = {.length = 1, .rows = 1};
    SX7Vec attributes[16] = {0}, varying[16] = {0};
    uint32_t *op = program.code[0];
    /* Read attribute 2 and four independent constants. Execute
     * (x+u0, y-u1, z*u2, w*u3) in one parallel instruction. */
    set(op, 58, 4, 2);
    set(op, 62, 1, 1);
    set(op, 55, 3, 7);
    set(op, 22, 5, 0);
    set(op, 27, 5, 12);
    set(op, 32, 5, 1);
    set(op, 37, 5, 13);
    set(op, 45, 1, 1);
    set(op, 0, 5, 2);
    set(op, 5, 5, 14);
    set(op, 10, 5, 3);
    set(op, 15, 5, 15);
    set(op, 106, 5, 21);
    set(op, 111, 5, 21);
    set(op, 94, 1, 1);
    set(op, 99, 1, 1);
    for (int lane = 0; lane < 4; lane++) {
        set(op, 71 + lane * 3, 3, lane);
    }
    attributes[2] = (SX7Vec){{2, 4, 6, 8}};
    program.uniforms[0] = (SX7Vec){{1, 2, 3, 4}};
    const SX7Vec expected = {{3, 2, 18, 32}};
    assert(sx7_vertex(&program, attributes, varying, &(unsigned){512}));
    assert(!memcmp(&expected, varying, sizeof(expected)));
    set(op, 71, 3, 5);                                  /* no such unit */
    assert(!sx7_vertex(&program, attributes, varying, &(unsigned){512}));
    set(op, 71, 3, 0);
    program.rows = 0;
    assert(!sx7_vertex(&program, attributes, varying, &(unsigned){512}));
    assert(sx7_half(0x3c00) == 1 && sx7_half(0xc000) == -2);
    assert(sx7_half(1) == 0x1p-24f && isnan(sx7_half(0x7fff)));

    /* A compositor shader spills a vector into a per-vertex row, then
     * reads it as a constant. The next vertex cannot see that store. */
    program.rows = 1;
    program.length = 2;
    uint32_t *load = program.code[1];
    memcpy(load, op, 16);
    set(op, 67, 2, 3);
    set(op, 86, 4, 12);
    set(op, 106, 5, 13);
    set(load, 46, 9, 2);
    set(load, 22, 5, 12);
    set(load, 27, 5, 22);
    set(load, 32, 5, 13);
    set(load, 37, 5, 22);
    set(load, 0, 5, 14);
    set(load, 5, 5, 22);
    set(load, 10, 5, 15);
    set(load, 15, 5, 22);
    memset(varying, 0, sizeof(varying));
    assert(sx7_vertex(&program, attributes, varying, &(unsigned){512}));
    assert(!memcmp(&expected, varying, sizeof(expected)));
    program.uniforms[0].c[1] = 3;
    assert(!sx7_vertex(&program, attributes, varying, &(unsigned){512}));
}

/* Count to an attribute in a loop that jumps back over two bundles. */
static void vertex_loop(void)
{
    SX7VertexProgram program = {.length = 5, .rows = 1, .uniforms = {{{1}}}};
    for (unsigned i = 0; i < 5; ++i) {
        static const uint8_t selectors[] = {0, 5, 10, 15, 22, 27, 32, 37, 106, 111};
        for (unsigned k = 0; k < sizeof(selectors); ++k) {
            set(program.code[i], selectors[k], 5, 21);
        }
        set(program.code[i], 71, 12, i == 3 ? 0xfff : 0xff8);
    }
    uint32_t (*op)[4] = program.code;
    set(op[0], 62, 1, 1);                               /* r1.x = attribute */
    set(op[0], 22, 5, 0);
    set(op[0], 27, 5, 22);
    set(op[0], 90, 4, 1);
    set(op[1], 22, 5, 4);                               /* r0.x += 1 */
    set(op[1], 27, 5, 12);
    set(op[2], 58, 4, 1);                               /* r2.x = r0.x < r1.x */
    set(op[2], 22, 5, 4);
    set(op[2], 27, 5, 0);
    set(op[2], 83, 3, 5);
    set(op[2], 90, 4, 2);
    set(op[3], 111, 5, 16);                             /* back to 1 if so */
    set(op[3], 103, 3, 2);
    set(op[3], 69, 2, 3);
    set(op[3], 116, 4, 13);
    set(op[3], 120, 8, 1);
    set(op[4], 22, 5, 4);                               /* varying = r0.x */
    set(op[4], 27, 5, 22);
    set(op[4], 94, 1, 1);
    const SX7Vec attributes[16] = {{{7}}};
    SX7Vec varying[16] = {0};
    unsigned steps = 2 + 3 * 7;
    assert(sx7_vertex(&program, attributes, varying, &steps) && varying[0].c[0] == 7 && !steps);
}

static void quad(void)
{
    /* Two adjacent triangles sharing a fractional diagonal. Reversing
     * its direction must leave exactly one triangle covering the sample. */
    float a[] = {1400.02002f, 653.97998f}, b[] = {1654.02002f, 399.980011f};
    float f = sx7_edge(a, b, 1400.5f, 653.5f), g = sx7_edge(b, a, 1400.5f, 653.5f);
    assert(f == -g && sx7_inside(f, a, b) != sx7_inside(g, b, a));
    pass.width = pass.height = 16;
    pass.directory = ROOT;
    pass.remaining = 1;
    raster.count = 1;
    SX7Draw *d = &raster.draws[0];
    *d = (SX7Draw){.fragment = SX7_FS_SOLID, .indices = {0, 1, 2, 0, 2, 3},
        .clip = {2, 1, 12, 13}, .blend = true, .uniform = {0.5f, 0, 0, 0.5f}};
    for (unsigned i = 0; i < 4; i++) {
        float x = i == 1 || i == 2, y = i >= 2;
        d->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0.5f, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x, y, 0, 0}};
    }
    /* The ARM driver emitted this clear word for RGBA (19,119,201,255).
     * Compare both the exposed clear and the premultiplied red overlay. */
    const uint32_t pp[7] = {[6] = 0xffc97713};
    assert(sx7_render(&mem, &pass, &raster, pp));
    assert(pass.pixels[0] == 0xff1377c9);
    assert(pass.pixels[16 + 2] == 0xff893b64);
    assert(render(0xff0000ff));
    for (unsigned i = 0; i < 256; i++) {
        unsigned x = i % 16, y = i / 16;
        bool inside = x >= 2 && x < 12 && y >= 1 && y < 13;
        /* Shared edge must be covered exactly once. */
        assert(pass.pixels[i] == (inside ? 0xff80007f : 0xff0000ff));
    }
    d->clip = (SX7Scissor){0, 0, 16, 16};
    d->fragment = SX7_FS_SAMPLE;
    d->uniform[4] = 1.0f;
    d->texture = (SX7Texture){.width = 16, .height = 16, .pitch = 16, .tiled = true,
                             .address = TEX, .texel_bytes = 4, .nearest = true};
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 7;
    for (int i = 0; i < 256; i++) {
        ram[TEX / 4 + sx7_texel(i % 16, i / 16)] = 0xff000000u + i;
    }
    assert(sx7_texel(1, 0) == 1 && sx7_texel(1, 1) == 2 && sx7_texel(0, 1) == 3);
    assert(render(0));
    for (unsigned i = 0; i < 256; i++) {
        assert(pass.pixels[i] == 0xff000000u + i);
    }
    d->texture.nearest = false;
    uint32_t pixel;
    assert(sx7_sample(&mem, &d->texture, raster.texture_pages, 0.5f, 0.5f, &pixel));
    assert(pixel == 0xff000080u);
    assert(!sx7_sample(&mem, &d->texture, raster.texture_pages, NAN, 1, &pixel));
    d->fragment = SX7_FS_RGB;
    d->uniform[4] = 0;
    ram[TEX / 4 + sx7_texel(4, 7)] = 0x00123456;
    assert(render(0xff0000ff));
    assert(pass.pixels[7 * 16 + 4] == 0xff123456);
    ram[TABLE / 4 + 3] = TEX | 5;
    assert(!render(0));
    /* The antialiased solid uses the minimum of two edge vectors and
     * needs no texture mapping, even on a partially covered pixel. */
    d->fragment = SX7_FS_SOLID_EDGE;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0] = (SX7Vec){{1, 1, 1, 1}};
        d->vertices[i].varying[1] = (SX7Vec){{2, 1, 0.5f, 1}};
    }
    assert(render(0xff0000ff));
    assert(pass.pixels[127] == 0xff4000bf);
    /* The spinner uses untransformed UVs with separate coverage and alpha. */
    ram[TABLE / 4 + 3] = TEX | 7;
    d->fragment = SX7_FS_SAMPLE_EDGE;
    d->uniform[4] = 0.5f;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[2] = (SX7Vec){{4.5f / 16, 7.5f / 16, 0, 0}};
    }
    ram[TEX / 4 + sx7_texel(4, 7)] = 0xff008000;
    assert(render(0xff0000ff));
    assert(pass.pixels[127] == 0xff0020bf);
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[3] = -1;
    }
    assert(render(0xff0000ff));
    assert(pass.pixels[127] == 0xff0000ff);
    d->fragment = SX7_FS_SOLID_EDGE;
    assert(render(0xff0000ff));
    assert(pass.pixels[127] == 0xff0000ff);

    /* The demo samples a bounded subrectangle of the atlas. Exercise both
     * bounds in both directions with opacity independent of the UV range. */
    d->fragment = SX7_FS_SAMPLE_CLAMP;
    d->uniform[4] = 4.5f / 16;
    d->uniform[5] = 2.5f / 16;
    d->uniform[6] = 6.5f / 16;
    d->uniform[7] = 7.5f / 16;
    d->uniform[8] = 0.5f;
    ram[TEX / 4 + sx7_texel(6, 2)] = 0xffff0000;
    for (unsigned i = 0; i < 4; i++) {
        d->vertices[i].varying[0] = (SX7Vec){{-1, 2, 0, 0}};
    }
    assert(render(0xff0000ff));
    assert(pass.pixels[127] == 0xff00407f);
    for (unsigned i = 0; i < 4; i++) {
        d->vertices[i].varying[0] = (SX7Vec){{2, -1, 0, 0}};
    }
    assert(render(0xff0000ff));
    assert(pass.pixels[127] == 0xff80007f);
}

/* The write-back unit needs to know which tiles a draw can reach: the
 * bounds of each triangle within the scissor, unless it is culled. */
static void touched_tiles(void)
{
    pass = (SX7Pass){.width = 60, .height = 40, .directory = ROOT, .remaining = 12};
    memset(pass.touched, 1, 13);
    raster.count = 3;
    for (unsigned n = 0; n < 3; ++n) {
        SX7Draw *d = &raster.draws[n];
        *d = (SX7Draw){.fragment = SX7_FS_SOLID, .indices = {0, 1, 2, 0, 2, 3}, .clip = {0, 0, 60, 40},
            .cull = n == 2 ? 3 : 0};
        for (unsigned i = 0; i < 4; ++i) {
            d->vertices[i].position = (SX7Vec){{i == 1 || i == 2 ? 32 : 17, i >= 2 ? 16 : 1, 0, 1}};
        }
    }
    SX7Draw *d = &raster.draws[1];                      /* one large triangle */
    d->clip = (SX7Scissor){40, 20, 50, 33};
    memcpy(d->indices, (const uint16_t[]){0, 1, 2, 0, 0, 0}, sizeof(d->indices));
    d->vertices[0].position = (SX7Vec){{-90, -90, 0, 1}};
    d->vertices[1].position = (SX7Vec){{300, -90, 0, 1}};
    d->vertices[2].position = (SX7Vec){{300, 300, 0, 1}};
    raster.draws[2].vertices[0].position.c[0] = 0;      /* culled */
    assert(render(0));
    /* The grid has twelve tiles. The byte behind it stays. */
    const uint8_t expected[13] = {0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 1, 1};
    assert(!memcmp(pass.touched, expected, sizeof(expected)));
    /* Triangles beyond each side of the scissor reach nothing. */
    static const float places[4][2] = {{2, 20}, {48, 20}, {24, 2}, {24, 36}};
    raster.count = 4;
    for (unsigned n = 0; n < 4; ++n) {
        d = &raster.draws[n];
        *d = (SX7Draw){.fragment = SX7_FS_SOLID, .indices = {0, 1, 2}, .clip = {20, 16, 40, 30}};
        for (unsigned i = 0; i < 3; ++i) {
            d->vertices[i].position = (SX7Vec){{places[n][0] + 4 * (i == 1), places[n][1] + 4 * (i == 2), 0, 1}};
        }
    }
    assert(render(0) && !memchr(pass.touched, 1, 12));
}

static void compare_triangles(void)
{
    uint32_t expected[16 * 16];
    assert(pass.width == 16 && pass.height == 16 && raster.count == 1);
    for (unsigned i = 0; i < 256; ++i) {
        raster.pixels[i] = 0xff433211;
    }
    unsigned budget = 1024;
    SX7Draw *d = raster.draws;
    if (d->texture.address) {
        assert(sx7_map_mips(&mem, &d->texture, ROOT, raster.texture_pages, raster.level_pages));
    }
    assert(sx7_triangle(&mem, &pass, &raster, d, 0, &budget));
    assert(sx7_triangle(&mem, &pass, &raster, d, 3, &budget));
    memcpy(expected, raster.pixels, sizeof(expected));
    assert(render(0xff433211));
    assert(!memcmp(expected, raster.pixels, sizeof(expected)));
}

static void rectangles(void)
{
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.fragment = SX7_FS_SOLID, .indices = {0, 1, 2, 0, 2, 3},
        .clip = {0, 1, 16, 13}, .blend = true, .uniform = {0.5f, 0, 0.25f, 0.5f}};
    const SX7Vertex *corners[4];
    const uint16_t orders[][6] = {{0, 1, 2, 3, 2, 0}, {0, 1, 3, 2, 1, 3},
                                  {0, 1, 2, 0, 1, 3}, {0, 1, 2, 1, 2, 1}};
    for (unsigned j = 0; j < 4; ++j) {
        memcpy(d->indices, orders[j], sizeof(d->indices));
        for (int n = -5; n <= 9; ++n) {
            for (unsigned i = 0; i < 4; ++i) {
                float x = i == 1 || i == 2, y = i >= 2;
                d->vertices[i].position = (SX7Vec){{12 * x + n * 0.25f, 13 * y + n * 0.5f, 0, 1}};
            }
            assert(sx7_rectangle(d, corners) == (j < 2));
            compare_triangles();
        }
    }
    memcpy(d->indices, orders[0], sizeof(d->indices));
    /* A clear folded into the first quad must keep the triangle fill rule,
     * including sample centers exactly on the last row or column. */
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        d->vertices[i].position = (SX7Vec){{16 * x + 0.5f, 16 * y + 0.5f, 0, 1}};
    }
    d->clip = (SX7Scissor){0, 0, 16, 16};
    compare_triangles();
    d->blend = SX7_REPLACE;
    compare_triangles();
    d->blend = SX7_OVER;
    d->clip.bottom = 15;
    compare_triangles();
    d->clip.bottom = 16;
    d->vertices[1].position.c[0] = d->vertices[2].position.c[0] = 15.5f;
    compare_triangles();
    d->vertices[1].position.c[1] += 0.125f;
    assert(!sx7_rectangle(d, corners));
    compare_triangles();
    d->indices[4] = 4;
    assert(!render(0));
}

static void solid_edge_rectangles(void)
{
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.fragment = SX7_FS_SOLID_EDGE, .clip = {0, 0, 16, 16},
        .uniform = {.375f, .5f, .125f, .625f}};
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2 ? 16 : 0, y = i >= 2 ? 16 : 0;
        d->vertices[i].position = (SX7Vec){{x + .25f, y - .25f, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x - .125f, 16 - x - .375f,
                                             y - .375f, 16 - y - .125f}};
        d->vertices[i].varying[1] = (SX7Vec){{1, 1, 1, 1}};
    }
    uint32_t state[16] = {0, 0, 0x5cbb5ad2, 0x3e, 0, 7, 7, 0x500000, 0xf807};
    const uint16_t orders[][6] = {{0, 1, 2, 3, 2, 0}, {0, 1, 3, 2, 1, 3}};
    for (unsigned j = 0; j < 2; ++j) {
        memcpy(d->indices, orders[j], sizeof(d->indices));
        d->clip = j ? (SX7Scissor){1, 1, 15, 16} : (SX7Scissor){0, 0, 16, 16};
        d->blend = SX7_REPLACE;
        compare_triangles();
        assert(raster.counts.rectangles == 1);
        d->blend = SX7_OVER;
        compare_triangles();
        assert(raster.counts.rectangles == 1);
        assert(sx7_color_state(state, &d->color, &d->blend) && d->blend == SX7_COMBINE);
        compare_triangles();
        assert(raster.counts.combined_rectangles == 1);
    }
    /* A constant half-step is ambiguous after float interpolation, even
     * though each vertex agrees. A sloping diagonal is not separable. */
    d->blend = SX7_OVER;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[1].c[0] = .5f / 256;
    }
    compare_triangles();
    assert(raster.counts.triangles == 1);
    d->vertices[3].varying[1].c[0] = 1;
    compare_triangles();
    assert(raster.counts.triangles == 1);
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[1].c[0] = 1;
    }
    d->vertices[0].position.c[0] = d->vertices[3].position.c[0] = 165.f / 8192;
    compare_triangles();
    assert(raster.counts.rectangles == 1);
    d->vertices[0].position.c[0] = d->vertices[3].position.c[0] = .1f;
    compare_triangles();
    assert(raster.counts.triangles == 1);
}

static void rectangle_textures(void)
{
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.fragment = SX7_FS_SAMPLE, .indices = {0, 1, 2, 3, 0, 2},
        .clip = {0, 0, 16, 12}, .blend = true, .uniform = {[4] = 0.625f},
        .texture = {.address = TEX, .texel_bytes = 4, .tiled = true, .width = 16,
                    .height = 16, .pitch = 16, .wrap = {SX7_EDGE, SX7_EDGE}}};
    for (unsigned i = 0; i < 256; ++i) {
        ram[TEX / 4 + sx7_texel(i % 16, i / 16)] = 0x80707000u | i;
    }
    for (unsigned i = 0; i < 4; ++i) {
        unsigned x = i >= 2, y = i == 1 || i == 2;
        d->vertices[i].position = (SX7Vec){{x * 16, y * 12, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x, 1 - 0.75f * y, 0, 0}};
    }
    compare_triangles();
    d->blend = false;
    d->uniform[4] = 1;
    assert(render(0x12345678));
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t pixel = 0x80707000u | ((15 - i / 16) * 16 + i % 16);
        assert(pass.pixels[i] == (i < 192 ? pixel : 0x12345678));
    }
    d->clip = (SX7Scissor){3, 2, 14, 16};
    d->fragment = SX7_FS_RGB;
    compare_triangles();
    d->fragment = SX7_FS_SAMPLE_CLAMP;
    d->uniform[4] = d->uniform[5] = 0.25f;
    d->uniform[6] = d->uniform[7] = 0.75f;
    d->uniform[8] = 0.5f;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[0] *= 0.5f;
    }
    compare_triangles();
    d->vertices[0].varying[0].c[0] = 1;
    const SX7Vertex *v[4];
    assert(sx7_rectangle(d, v) && !sx7_rect_program(d, v));
    compare_triangles();

    /* Separable antialiasing distances and padded image coordinates.
     * Compare both orientations of the quad's diagonal. */
    d->clip = (SX7Scissor){1, 2, 16, 16};
    d->blend = SX7_OVER;
    for (unsigned i = 0; i < 4; ++i) {
        float x = i >= 2, y = i == 1 || i == 2;
        d->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x * 2, 1.5f - y, 1 - x, y * 4 - 0.5f}};
        d->vertices[i].varying[1] = (SX7Vec){{1, .75f, 1, 2 - x}};
        d->vertices[i].varying[2] = (SX7Vec){{x, 1 - y, 0, 1}};
    }
    assert(sx7_rectangle(d, v));
    d->uniform[4] = 0.5f;
    d->fragment = SX7_FS_SAMPLE_EDGE;
    assert(sx7_rect_program(d, v));
    compare_triangles();
    d->fragment = SX7_FS_EDGE;
    assert(sx7_rect_program(d, v));
    compare_triangles();
    memcpy(d->indices, (uint16_t[]){0, 1, 3, 1, 2, 3}, sizeof(d->indices));
    compare_triangles();
    d->vertices[0].varying[1].c[3] -= .125f;
    assert(!sx7_rect_program(d, v));
    compare_triangles();
}

static void split_sampler(void)
{
    /* Noncontiguous RAM pages, with the filter footprint split across
     * their boundary. Change the mapping underneath the next job. */
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.fragment = SX7_FS_SAMPLE, .indices = {0, 1, 2, 0, 2, 3},
        .clip = {0, 0, 16, 16}, .uniform = {0, 0, 0, 0, 1},
        .texture = {.address = TEX + 4092, .width = 2, .height = 1, .pitch = 2, .texel_bytes = 4}};
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].position = (SX7Vec){{i == 1 || i == 2 ? 16 : 0, i >= 2 ? 16 : 0, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{.5f, .5f, 0, 0}};
    }
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 20480 | 3;
    ram[16380 / 4] = 0xff0000ff;
    ram[16384 / 4] = 0xffff0000;
    ram[20480 / 4] = 0xff00ff00;
    for (unsigned i = 0; i < 2; ++i) {
        mem.page = i ? read_page : NULL;
        assert(render(0));
        assert(pass.pixels[18] == 0xff008080);
    }
    ram[TABLE / 4 + 4] = 16384 | 3;
    assert(render(0));
    assert(pass.pixels[18] == 0xff800080);
    ram[TABLE / 4 + 4] = sizeof(ram) | 3;
    assert(!render(0) && !pass.pixels);
    ram[TABLE / 4 + 4] = 20480 | 5;
    assert(!render(0) && !pass.pixels);
    /* Point samples may be copied in runs but the pages are still
     * disjoint. Put the split at each position within a SIMD group. */
    ram[TABLE / 4 + 4] = 20480 | 3;
    d->texture.nearest = d->texture.min_nearest = true;
    d->texture.pitch = d->texture.width = 16;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[0] = i == 1 || i == 2;
    }
    for (unsigned split = 1; split < 16; ++split) {
        d->texture.address = TEX + 4096 - 4 * split;
        for (unsigned i = 0; i < 16; ++i) {
            unsigned base = i < split ? 16384 : 20480;
            ram[base / 4 + i - split] = 0x81404040u + i;
        }
        d->blend = SX7_REPLACE;
        d->uniform[4] = 1;
        compare_triangles();
        d->blend = SX7_OVER;
        d->uniform[4] = 0.625f;
        compare_triangles();
    }
    /* A clipped row crosses two U-interleaved tiles. Walk the page
     * break through them and include misaligned scalar fallbacks. */
    d->texture.tiled = true;
    d->texture.pitch = d->texture.width = 32;
    d->texture.height = 16;
    for (unsigned split = 1; split < 512; ++split) {
        d->texture.address = TEX + 4096 - 4 * split;
        for (unsigned i = 0; i < 512; ++i) {
            unsigned base = i < split ? 16384 : 20480;
            ram[base / 4 + i - split] = (i + 1) * 0x974d4789u;
        }
        d->clip.left = (split >> 4) & 3;
        d->clip.right = 16 - ((split >> 6) & 3);
        d->blend = split & 32 ? SX7_OVER : SX7_REPLACE;
        d->uniform[4] = split & 128 ? 1 : 0.625f;
        d->texture.nearest = d->texture.min_nearest = true;
        for (unsigned i = 0; i < 4; ++i) {
            float x = i == 1 || i == 2;
            d->vertices[i].varying[0] = (SX7Vec){{0.25f + x * 0.5f, i >= 2, 0, 0}};
        }
        compare_triangles();
        /* Put two-tap filtering on every possible page break, including
         * odd starts, short tails and four different weights per group. */
        d->texture.nearest = d->texture.min_nearest = false;
        for (unsigned i = 0; i < 4; ++i) {
            float x = i == 1 || i == 2;
            float u = (split & 1) ? 1 - x : x;
            d->vertices[i].varying[0] = (SX7Vec){{0.3125f + u * 0.375f, i >= 2 ? 1.125f : 0, 0, 0}};
        }
        compare_triangles();
#ifdef __SSE2__
        if (!d->clip.left) {
            /* The mirrored source walks the same texels in reverse.
             * Its taps cannot be shared in forward order. */
            assert(raster.levels[0].plain && !raster.levels[0].point);
            assert(raster.levels[0].shared_taps == !(split & 1));
        }
#endif
    }
    ram[TABLE / 4 + 4] = 0;
}

/* Compare a clipped row of packed browser texels against two scalar
 * triangles. Only the page table points at the correct second page. */
static void split_packed(void)
{
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.fragment = SX7_FS_SAMPLE, .indices = {0, 1, 2, 0, 2, 3},
        .texture = {.width = 32, .height = 16, .pitch = 32, .texel_bytes = 2,
                    .format = SX7_TEX_BGRA4444, .border = 0xaa221144}};
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 20480 | 3;
    for (unsigned i = 0; i < 1024; ++i) {
        ram[TEX / 4 + i] = (i + 1) * 0x9ed54321u;
        ram[20480 / 4 + i] = (i + 7) * 0x5372aa91u;
    }
    for (unsigned split = 1; split < 512; split++) {
        SX7Texture *t = &d->texture;
        t->address = TEX + 4096 - 2 * split;
        t->reverse = (split & 8) != 0;
        t->swap = (split & 16) != 0;
        t->wrap[0] = t->wrap[1] = (split & 64) ? SX7_EDGE : SX7_REPEAT;
        d->clip = (SX7Scissor){(split >> 5) & 3, 0, 16 - ((split >> 7) & 3), 16};
        d->blend = split & 4 ? SX7_OVER : SX7_REPLACE;
        d->uniform[4] = split & 2 ? .625f : 1;
        for (unsigned path = 0; path < 4; path++) {
            t->tiled = (path & 1) != 0;
            t->nearest = t->min_nearest = path < 2;
            for (unsigned i = 0; i < 4; ++i) {
                float x = i == 1 || i == 2, y = i >= 2;
                float u = t->nearest ? .25f + .5f * x : .3125f + .375f * x;
                d->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0, 1}};
                d->vertices[i].varying[0] = (SX7Vec){{u, 1 - y * 1.125f, 0, 0}};
            }
            compare_triangles();
#ifdef __SSE2__
            if (path >= 2 && t->reverse == t->swap) {
                assert(raster.levels[0].packed4444 && !raster.levels[0].point);
                assert(raster.levels[0].shared_taps == !d->clip.left);
            }
#endif
        }
    }
    d->texture.wrap[0] = d->texture.wrap[1] = SX7_BORDER;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[0] -= .35f;
    }
    compare_triangles();
    mem.page = NULL;
    compare_triangles();
    mem.page = read_page;
    ram[TABLE / 4 + 4] = 0;
    assert(!render(0) && !pass.pixels);
}

static void shade_spans(void)
{
    uint32_t a[25], b[25], dst[25], expected[25];
    for (unsigned y = 0; y <= 256; ++y) {
        for (unsigned alpha = 0; alpha <= 256; ++alpha) {
            unsigned first = y % 4;
            unsigned n = 1 + (alpha + y) % 21;
            bool over = (alpha ^ y) & 1;
            for (unsigned i = 0; i < 25; ++i) {
                a[i] = ((i + 3) * 0xf58663abu) ^ (alpha * 0x01010101u);
                b[i] = (i + 11) * 0x8715ad47u ^ (y << 24);
                expected[i] = dst[i] = (i + alpha) * 0x97863f59u;
            }
            a[first] = 0x00ff00ff;
            b[first] = 0xff00ff00;
            for (unsigned i = first; i < first + n; ++i) {
                uint32_t v = sx7_mix(a[i], b[i], y);
                expected[i] = sx7_modulate(v, expected[i], false, over, alpha);
            }
            sx7_shade_span(dst + first, a + first, y ? b + first : NULL, n, y, alpha, over);
            assert(!memcmp(dst, expected, sizeof(expected)));
        }
    }
}

static void gradients(void)
{
    /* Alternating columns show whether the sampler took one tap or
     * averaged across the texel boundary. Map u along the screen's y
     * axis to force triangle interpolation, including a clipped lane. */
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.fragment = SX7_FS_SAMPLE, .indices = {0, 1, 2, 0, 2, 3},
        .clip = {1, 1, 15, 15}, .uniform = {0, 0, 0, 0, 1},
        .texture = {.address = TEX, .width = 16, .height = 1, .pitch = 16,
                    .texel_bytes = 4, .nearest = true}};
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    for (unsigned i = 0; i < 16; ++i) {
        ram[TEX / 4 + i] = i & 1 ? 0xffffffff : 0xff000000;
    }
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        d->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{2 * y, x, 0, 0}};
    }
    assert(render(0));
    assert(pass.pixels[17] == 0xff808080 && pass.pixels[222] == 0xff808080);
    d->texture.min_nearest = true;
    d->texture.nearest = false;
    assert(render(0));
    assert(pass.pixels[17] == 0xffffffff && pass.pixels[222] == 0xffffffff);

    /* A shader clamp makes one quad magnify while its neighbour
     * minifies. Check the same coordinate expression via the general PP. */
    d->fragment = SX7_FS_SAMPLE_CLAMP;
    d->texture.unnormalized = true;
    d->uniform[4] = d->uniform[5] = 0;
    d->uniform[6] = 8;
    d->uniform[7] = d->uniform[8] = 1;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[0] *= 16;
    }
    uint32_t expected[256];
    assert(render(0));
    assert(pass.pixels[17] == 0xffffffff && pass.pixels[222] == 0xff808080);
    memcpy(expected, pass.pixels, sizeof(expected));
    SX7FragmentProgram *p = &d->program;
    p->varyings = 1;
    p->coord[0] = sx7_pp_emit(p, PP_VARYING, 0, 0);
    p->coord[1] = sx7_pp_emit(p, PP_VARYING, 1, 0);
    uint8_t ceiling = sx7_pp_emit(p, PP_UNIFORM, 6, 0);
    p->coord[0] = sx7_pp_emit(p, PP_MIN, p->coord[0], ceiling);
    for (unsigned k = 0; k < 4; ++k) {
        p->color[k] = sx7_pp_emit(p, PP_TEXTURE, k, 0);
    }
    d->fragment = SX7_FS_PROGRAM;
    assert(render(0));
    assert(!memcmp(expected, pass.pixels, sizeof(expected)));
}

static void blending(void)
{
    uint32_t state[16] = {0x00220011, 0x00440033, 0xfc8bc2d2, 0x3e, 0, 7, 7, 0x800000, 0xf807};
    SX7Blend mode;
    SX7Color c;
    assert(sx7_color_state(state, &c, &mode) && mode == SX7_OVER);
    assert(c.constant == 0x44332211 && c.mask == UINT32_MAX && c.ref == 128);
    for (unsigned a = 0; a < 256; ++a) {
        for (unsigned level = 0; level < 256; ++level) {
            uint32_t src = (a << 24) | (level << 16) | ((255 - level) << 8) | a;
            uint32_t dst = level * 0x01010101u;
            uint32_t result = sx7_over(src, dst);
            assert(result == sx7_combine(&c, src, dst));
            for (unsigned k = 0; k < 32; k += 8) {
                unsigned n = ((src >> k) & 255) + (level * (255 - a) + 127) / 255;
                assert(((result >> k) & 255) == (n > 255 ? 255 : n));
            }
        }
    }
    const uint32_t src = 0x8011ff44, dst = 0x40998830;
    state[2] = 0xfc3b1ad2;
    assert(sx7_color_state(state, &c, &mode) && mode == SX7_REPLACE);
    assert(sx7_combine(&c, src, dst) == src);
    for (unsigned mask = 0; mask < 16; ++mask) {
        state[2] = 0x0c3b1ad2 | (mask << 28);
        assert(sx7_color_state(state, &c, &mode) && (mode == SX7_REPLACE) == (mask == 15));
        uint32_t result = sx7_combine(&c, src, dst);
        for (unsigned i = 0; i < 4; ++i) {
            unsigned bit = i == 3 ? i : 2 - i;
            unsigned word = (mask & (1u << bit)) ? src : dst;
            assert(((result ^ word) & (255u << (8 * i))) == 0);
        }
    }
    /* Alpha comparisons include both equality and the two adjacent values. */
    for (unsigned fn = 0; fn < 8; ++fn) {
        state[8] = 0xf800 + fn;
        assert(sx7_color_state(state, &c, &mode));
        for (unsigned a = 127; a <= 129; ++a) {
            bool pass[] = {false, a < 128, a == 128, a <= 128, a > 128, a != 128, a >= 128, true};
            assert(sx7_combine(&c, a << 24, dst) == (pass[fn] ? a << 24 : dst));
        }
    }
    /* Straight alpha, additive, subtract, reverse subtract, min and max. */
    state[2] = 0xfc8bc412;
    assert(sx7_color_state(state, &c, &mode) && mode == SX7_COMBINE);
    assert(sx7_combine(&c, 0x80ff0000, 0xff0000ff) == 0xff80007f);
    for (unsigned op = 0; op <= 5; op++) {
        if (op == 3) {
            continue;
        }
        unsigned expect[] = {44, 0, 144, 0, 50, 144};
        assert(sx7_channel((SX7Equation){op, 11, 11}, 0, 94, 50, 0) == expect[op]);
    }
    assert(sx7_channel((SX7Equation){2, 11, 11}, 0, 205, 60, 0) == 255);
    assert(sx7_channel((SX7Equation){2, 2, 3}, 8, 0xff00, 0, c.constant) == 0x22);
    assert(sx7_channel((SX7Equation){2, 18, 3}, 8, 0xff00, 0, c.constant) == 0x44);
    assert(sx7_factor(4, 8, src, 0xee000000, 0) == 0x11);
    assert(sx7_factor(4, 24, src, 0xee000000, 0) == 255);
    for (unsigned op = 0; op < 16; ++op) {
        state[2] = 0xfc00001b | (op << 6) | ((op ^ 15) << 16);
        assert(sx7_color_state(state, &c, &mode) && mode == SX7_COMBINE);
        uint32_t result = sx7_combine(&c, src, dst);
        for (unsigned i = 0; i < 32; ++i) {
            unsigned bit = ((src >> i) & 1) * 2 + ((dst >> i) & 1);
            assert(((result >> i) & 1) == (((op >> bit) & 1) ^ (i >= 24)));
        }
    }
    for (unsigned bad = 0; bad < 6; ++bad) {
        uint32_t invalid[] = {0xfc3b1952, 0xfc3b1ad6, 0xfc3b1af2, 0xfc5b1ad2, 0xfc3b3ad2, 0xf83b1ad2};
        state[2] = invalid[bad];
        assert(!sx7_color_state(state, &c, &mode));
    }
    state[2] = 0xfc3b1ad2;
    state[8] = 0xf887;                                  /* alpha to coverage without samples */
    assert(!sx7_color_state(state, &c, &mode));
    state[8] = 0xf807;
    state[5] = 0x207;
    assert(sx7_color_state(state, &c, &mode) && c.depth.active && c.depth.face[0].pass == 1);
    state[5] = 7;
    state[3] |= 1;
    assert(sx7_color_state(state, &c, &mode) && c.depth.active && c.depth.write);
    state[3] |= 1 << 11; /* fragment writes depth */
    assert(sx7_color_state(state, &c, &mode) && c.depth.written && sx7_color_general(&c));
    state[3] = 0xfc02003e; /* polygon offset */
    assert(sx7_color_state(state, &c, &mode) && c.depth.offset_scale == 0.5f && c.depth.offset_units == -2);
}

static void combined_spans(void)
{
    /* All 256 alpha values, mixed destination alpha, every mask and
     * comparison. Include the unaligned ends and guards in every check. */
    const uint32_t controls[] = {
        0xfc8bc412, 0xfc80c412, 0xfcbb5ad2, 0xfc3b1ad2, 0xfc8bc2d2,
        0xfcb3c2d2, 0xfc8b4412, 0xfc8bc410, 0xfc00001b | (6u << 6) | (9u << 16)
    };
    uint32_t state[16] = {0x00550033, 0x00110077, 0, 0x3e, 0, 7, 7, 0, 0xf807};
    uint32_t dst[267], src[267], expected[267];
    for (unsigned k = 0; k < sizeof(controls) / sizeof(*controls); ++k) {
        for (unsigned bits = 0; bits < 128; ++bits) {
            state[2] = (controls[k] & 0x0fffffff) | (bits << 28);
            state[8] = 0xf800 | (bits >> 4);
            state[7] = (bits * 47 & 255) << 16;
            SX7Blend mode;
            SX7Color c;
            assert(sx7_color_state(state, &c, &mode));
            unsigned start = 1 + (bits & 3), end = start + 256 + ((bits >> 2) & 3);
            for (unsigned i = 0; i < 267; ++i) {
                src[i] = (i << 24) | ((i * 0x9675d7u + bits) & 0xffffff);
                dst[i] = (i + bits) * 0x797471f3u;
                expected[i] = i < start || i >= end ? dst[i] : sx7_combine(&c, src[i], dst[i]);
            }
            sx7_combine_span(&c, dst + start, src + start, end - start);
            assert(!memcmp(dst, expected, sizeof(dst)));
        }
    }
}

static void combined_rectangles(void)
{
    /* Compare the optimized clear and clipped rows with the two scalar
     * triangles, including a row split between nonadjacent physical pages. */
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .uniform = {.25f, 1, .5f, .5f, .625f}};
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 20480 | 3;
    for (unsigned i = 0; i < 256; ++i) {
        unsigned page = i < 5 ? TEX / 4 + 1024 : 20480 / 4;
        ram[page + i - 5] = (i + 1) * 0x851541c9u;
    }
    uint32_t state[16] = {0, 0, 0, 0x3e, 0, 7, 7, 0x500000, 0xf807};
    const uint32_t modes[] = {0xfc8bc412, 0xfc80c412, 0x5cbb5ad2, 0xbc3b1ad2, 0x7c8bc2d2, 0xfc8bc410};
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        d->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x, 1 - y, 0, 1}};
    }
    const SX7Vertex *v[4];
    assert(sx7_rectangle(d, v));
    for (unsigned j = 0; j < sizeof(modes) / sizeof(*modes); ++j) {
        state[2] = modes[j];
        for (unsigned i = 0; i < 32; ++i) {
            state[8] = i & 1 ? 0xf806 : 0xf807;
            assert(sx7_color_state(state, &d->color, &d->blend) && d->blend == SX7_COMBINE);
            d->clip = i & 2 ? (SX7Scissor){3, 2, 14, 13} : (SX7Scissor){0, 0, 16, 16};
            d->fragment = SX7_FS_SOLID;
            d->texture = (SX7Texture){0};
            assert(sx7_rect_program(d, v));
            compare_triangles();
            assert(raster.counts.combined_rectangles == 1 && raster.counts.rectangles == 1);
            assert(!raster.counts.triangles && !raster.counts.general_programs);
            d->fragment = i & 4 ? SX7_FS_RGB : SX7_FS_SAMPLE;
            d->texture = (SX7Texture){.address = TEX + 4096 - 20, .width = i & 8 ? 8 : 16,
                .height = 16, .pitch = 16, .texel_bytes = 4, .tiled = (i & 16) != 0,
                .wrap = {SX7_EDGE, SX7_EDGE}};
            assert(sx7_rect_program(d, v));
            compare_triangles();
        }
    }
    d->color.depth.active = true;
    assert(!sx7_rect_program(d, v));
    d->color.depth.active = false;
    d->cull = 1;
    assert(!sx7_rect_program(d, v));
    compare_triangles();
    assert(raster.counts.triangles == 1 && !raster.counts.combined_rectangles && !raster.counts.rectangles);
}

static void depth_stencil(void)
{
    for (unsigned i = 0; i <= 255; ++i) {
        unsigned results[] = {i, 83, 0, 255 - i, (i + 1) % 256, (i + 255) % 256,
                              i == 255 ? 255 : i + 1, i ? i - 1 : 0};
        for (unsigned op = 0; op < 8; ++op) {
            assert(sx7_stencil(op, 83, i) == results[op]);
            assert(sx7_compare(op, i, 83) == !!(op & (i < 83 ? 1 : i > 83 ? 4 : 2)));
        }
    }
    /* Two partly overlapping quads. A sloped red surface writes Z.
     * The green surface tests against it, with distinct stencil operations
     * for front and back faces. Its two triangles have opposite winding. */
    pass = (SX7Pass){.width = 19, .height = 17, .remaining = 4, .directory = ROOT};
    const uint32_t pp[7] = {[4] = 0xffffff, [5] = 0xa1, [6] = 0xffff0000};
    uint32_t state[16] = {[2] = 0xfc3b1ad2, [3] = 0x33, [5] = 7, [6] = 7, [8] = 0xf807};
    SX7Draw *a = raster.draws, *b = a + 1;
    *a = (SX7Draw){.fragment = SX7_FS_SOLID, .indices = {0, 1, 2, 0, 2, 3},
                   .clip = {0, 0, 19, 17}, .uniform = {1, 0, 0, 1}};
    assert(sx7_color_state(state, &a->color, &a->blend));
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        a->vertices[i].position = (SX7Vec){{20 * x, 20 * y, x, 1}};
    }
    *b = *a;
    b->clip.left = 1;
    b->indices[4] = 3;
    b->indices[5] = 2;
    b->uniform[0] = 0;
    b->uniform[1] = 1;
    for (unsigned i = 0; i < 4; ++i) {
        b->vertices[i].position.c[2] = 0.5f;
    }
    state[5] = 0xf0a50200 | (6 << 6) | 2; /* masked equal, saturating increment on Z failure */
    state[6] = 0xf0ae0200 | (5 << 6) | 2; /* masked equal, wrapping decrement on Z failure */
    state[7] = 0x0f0f;                     /* write only the low nibble */
    raster.count = 2;
    for (unsigned reverse = 0; reverse <= 1; ++reverse) {
        state[14] = reverse << 12;
        assert(sx7_color_state(state, &b->color, &b->blend));
        assert(sx7_render(&mem, &pass, &raster, pp));
        assert(pass.depth_pixels && pass.pixels);
        for (unsigned y = 0; y < 32; ++y) {
            for (unsigned x = 0; x < 32; ++x) {
                unsigned tile = 2 * (y / 16) + x / 16;
                uint32_t word = pass.depth_pixels[256 * tile + sx7_texel(x, y)];
                if (x >= 19 || y >= 17) {
                    assert(word == 0xa1ffffff); /* cleared padded area */
                    continue;
                }
                bool front = (x < y) == reverse;
                unsigned s = !x ? 0xa1 : x < 10 ? (front ? 0xa2 : 0xa0) : (front ? 0xa5 : 0xae);
                unsigned z = x < 10 ? (0xffffff * (2 * x + 1) + 20) / 40 : 0x800000;
                assert(word == (s << 24 | z));
                assert(pass.pixels[y * 19 + x] == (x < 10 ? 0xffff0000 : 0xff00ff00));
            }
        }
    }
    state[8] = 0xf800; /* alpha NEVER must suppress every depth and stencil operation */
    assert(sx7_color_state(state, &b->color, &b->blend));
    assert(sx7_render(&mem, &pass, &raster, pp));
    assert(pass.pixels[11] == 0xffff0000 && (pass.depth_pixels[sx7_texel(11, 0)] >> 24) == 0xa1);
    state[8] = 0xf807;
    state[5] = state[6] = 0xffbc0000 | (3 << 3) | 2; /* stencil mismatch inverts */
    assert(sx7_color_state(state, &b->color, &b->blend));
    assert(sx7_render(&mem, &pass, &raster, pp));
    assert(pass.pixels[11] == 0xffff0000 && (pass.depth_pixels[sx7_texel(11, 0)] >> 24) == 0xae);
    uint32_t invalid[7] = {[4] = 0x1000000};
    assert(!sx7_render(&mem, &pass, &raster, invalid) && !pass.depth_pixels && !pass.pixels);
}

static void sampler(void)
{
    SX7Texture t = {.address = TEX, .texel_bytes = 4, .width = 2, .height = 1,
                    .pitch = 2, .border = 0xff0000ff, .wrap = {SX7_REPEAT, SX7_EDGE}};
    const uint32_t map[] = {TEX};
    uint32_t p;
    ram[TEX / 4] = 0xffff0000;
    ram[TEX / 4 + 1] = 0xff00ff00;
    assert(sx7_sample(&mem, &t, map, 0, 0, &p) && p == 0xff808000);
    assert(sx7_sample(&mem, &t, map, -1.25f, 1, &p) && p == 0xff00ff00);
    t.wrap[0] = SX7_MIRROR;
    assert(sx7_sample(&mem, &t, map, 0, 0, &p) && p == 0xffff0000);
    assert(sx7_sample(&mem, &t, map, 1.25f, 0, &p) && p == 0xff00ff00);
    assert(sx7_sample(&mem, &t, map, -2.25f, 0, &p) && p == 0xffff0000);
    t.wrap[0] = SX7_BORDER;
    assert(sx7_sample(&mem, &t, map, -1, 0, &p) && p == t.border);
    assert(sx7_sample(&mem, &t, map, 0, 0, &p) && p == 0xff800080);
    t.wrap[0] = SX7_CLAMP;
    assert(sx7_sample(&mem, &t, map, -1, 0, &p) && p == 0xff800080);
    t.wrap[0] = SX7_EDGE | SX7_MIRROR;
    assert(sx7_sample(&mem, &t, map, -1, 0, &p) && p == 0xff00ff00);
    t.unnormalized = t.nearest = true;
    t.wrap[0] = SX7_REPEAT;
    assert(sx7_sample(&mem, &t, map, 2.5f, -1, &p) && p == 0xffff0000);
    assert(sx7_sample(&mem, &t, map, -0.5f, 1, &p) && p == 0xff00ff00);
    assert(!sx7_sample(&mem, &t, map, INFINITY, -1, &p));
}

static void packed_attributes(void)
{
    /* Alternate half-word offsets in a six-byte record. */
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 7;
    ram[TEX / 4 + 1] = 0xfffe1234;
    ram[TEX / 4 + 2] = 0x80007fff;
    SX7Vec v = {0};
    assert(sx7_attributes(&mem, ROOT, TEX, (6 << 11) | (4 << 2) | 2, 1, &v));
    assert(v.c[0] == -2 && v.c[1] == 32767 && v.c[2] == -32768 && v.c[3] == 1);
    assert(sx7_attributes(&mem, ROOT, TEX, (6 << 11) | (10 << 2) | 2, 1, &v));
    assert(v.c[0] == -2 / 32767.0f && v.c[1] == 1 && v.c[2] == -1 && v.c[3] == 1);
    ram[TEX / 4 + 1] = 0x8000ffff;
    assert(sx7_attributes(&mem, ROOT, TEX, (4 << 11) | (11 << 2) | 1, 1, &v));
    assert(v.c[0] == 1 && v.c[1] == 32768 / 65535.0f && !v.c[2] && v.c[3] == 1);
    ram[TEX / 4] = 0x7f800000;
    assert(sx7_attributes(&mem, ROOT, TEX + 2, (8 << 2) | 3, 0, &v));
    assert(v.c[0] == -1 && v.c[1] == 1 && v.c[2] == -1 / 127.0f && v.c[3] == v.c[2]);
    ram[TEX / 4] = 0xc0003c00;
    assert(sx7_attributes(&mem, ROOT, TEX, (3 << 2) | 1, 0, &v));
    assert(v.c[0] == 1 && v.c[1] == -2 && !v.c[2] && v.c[3] == 1);
    assert(!sx7_attributes(&mem, ROOT, TEX + 1, (3 << 2) | 1, 0, &v));
    assert(!sx7_attributes(&mem, ROOT, TEX, (12 << 2) | 3, 0, &v));
    assert(!sx7_attributes(&mem, ROOT, TEX + 4094, (4 << 2) | 1, 0, &v));
    assert(!sx7_attributes(&mem, ROOT, UINT32_MAX - 3, (8 << 11) | (8 << 2) | 3, 1, &v));
}

static void tinted_mask(void)
{
    /* A padded A8 mask on the last byte of a page. A four-byte fetch per
     * pixel would wrongly require the next page to be mapped. */
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 7;
    ram[TEX / 4] = TEX + 64;
    uint32_t *desc = ram + (TEX + 64) / 4;
    desc[0] = 0x0a | (32u << 16);
    desc[2] = 256 | 4096;
    set(desc, 86, 13, 32);
    set(desc, 99, 13, 2);
    set(desc, 222, 16, (TEX + 4032) >> 6);
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .clip = {0, 0, 4, 1},
                   .fragment = SX7_FS_MASK};
    assert(sx7_texture(&mem, ROOT, TEX, &d->texture));
    assert(d->texture.texel_bytes == 1 && d->texture.pitch == 32 && d->texture.nearest);
    ram[(TEX + 4092) / 4] = 0xff804000;
    ram[TEX / 4 + 3] = 0xff0080ff;
    SX7Vec color = {0};
    assert(sx7_attributes(&mem, ROOT, TEX + 4, (8 << 11) | (9 << 2) | 3, 1, &color));
    assert(color.c[0] == 1 && color.c[1] == 128 / 255.0f && !color.c[2] && color.c[3] == 1);
    assert(!sx7_attributes(&mem, ROOT, TEX + 4, (8 << 11) | (9 << 2) | 3, 512, &color));
    for (unsigned i = 0; i < 4; i++) {
        float x = (i == 1 || i == 2) ? 4 : 0;
        d->vertices[i].position = (SX7Vec){{x, i >= 2, 0.5f, 1}};
        d->vertices[i].varying[0] = color;
        d->vertices[i].varying[1] = (SX7Vec){{(28 + x) / 32, 0.75f, 0, 0}};
    }
    pass = (SX7Pass){.directory = ROOT, .remaining = 1, .width = 4, .height = 1};
    raster.count = 1;
    assert(render(0));
    assert(pass.pixels[0] == 0 && pass.pixels[1] == 0x40402000);
    assert(pass.pixels[2] == 0x80804000 && pass.pixels[3] == 0xffff8000);
    d->texture.nearest = false;
    uint32_t pixel = 0;
    assert(sx7_sample(&mem, &d->texture, raster.texture_pages, 29.0f / 32, 0.75f, &pixel));
    assert(pixel == 0x20000000);
    desc[0] = 0x0a | (31u << 16);
    assert(!sx7_texture(&mem, ROOT, TEX, &d->texture));
}

/* Every halfword must expand identically on the mapped and word
 * paths, including when four distinct colors share a vector. */
static void packed_expansion(void)
{
    raster.texture_ram[0] = (const uint8_t *)ram + TEX;
    for (unsigned i = 0; i < 65536; i += 4) {
        ram[TEX / 4] = i | ((i + 1) << 16);
        ram[TEX / 4 + 1] = (i + 2) | ((i + 3) << 16);
        for (unsigned rotate = 0; rotate < 2; ++rotate) {
#ifdef __SSE2__
            __m128i group = _mm_loadl_epi64((const __m128i *)raster.texture_ram[0]);
            uint32_t expanded[4];
            _mm_storeu_si128((__m128i *)expanded, sx7_unpack_4444(group, rotate));
#endif
            for (unsigned j = 0; j < 4; ++j) {
                uint32_t expected = sx7_unpack(SX7_TEX_BGRA4444, i + j);
                if (rotate) {
                    expected = sx7_swap_rb(__builtin_bswap32(expected));
                }
                assert(sx7_4444_at(&raster, j * 2, rotate) == expected);
#ifdef __SSE2__
                assert(expanded[j] == expected);
#endif
            }
        }
    }
}

static void packed_textures(void)
{
    /* Two rows ending at the last byte of the only mapped page. */
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 7;
    ram[TEX / 4] = TEX + 64;
    uint32_t *desc = ram + (TEX + 64) / 4;
    desc[0] = 0x10 | (32u << 16);
    desc[2] = 256 | 4096;
    set(desc, 86, 13, 16);
    set(desc, 99, 13, 2);
    set(desc, 222, 16, (TEX + 4032) >> 6);
    SX7Texture t;
    assert(sx7_texture(&mem, ROOT, TEX, &t));
    assert(t.texel_bytes == 2 && t.pitch == 16 && !t.tiled && !t.opaque);
    uint32_t map[2] = {0, 0x12345678}, pixel;
    assert(sx7_map_texture(&mem, &t, ROOT, map));
    assert(map[0] == TEX && map[1] == 0x12345678);
    for (unsigned v = 0; v < 65536; v++) {
        ram[(TEX + 4092) / 4] = v << ((v & 1) * 16);
        assert(sx7_fetch(&mem, &t, map, 14 + (v & 1), 1, &pixel));
        for (unsigned c = 0; c < 4; c++) {
            assert(((pixel >> (8 * c)) & 255) == ((v >> (4 * c)) & 15) * 255 / 15);
        }
    }
    ram[(TEX + 4092) / 4] = 0xf70c1234;
    assert(sx7_fetch(&mem, &t, map, 14, 1, &pixel) && pixel == 0x11223344);
    assert(sx7_fetch(&mem, &t, map, 15, 1, &pixel) && pixel == 0xff7700cc);
    assert(!sx7_fetch(&mem, &t, map, 16, 1, &pixel));
    desc[0] |= 128;
    assert(sx7_texture(&mem, ROOT, TEX, &t));
    assert(sx7_fetch(&mem, &t, map, 14, 1, &pixel) && pixel == 0x11443322);
    desc[0] = 0x50 | (32u << 16);
    assert(sx7_texture(&mem, ROOT, TEX, &t) && t.reverse && !t.swap);
    assert(sx7_fetch(&mem, &t, map, 14, 1, &pixel) && pixel == 0x44332211);
    desc[0] |= 128;
    assert(sx7_texture(&mem, ROOT, TEX, &t) && t.reverse && t.swap);
    assert(sx7_fetch(&mem, &t, map, 14, 1, &pixel) && pixel == 0x44112233);
    ram[(TEX + 4092) / 4] = 0xb11f333f;
    assert(sx7_fetch(&mem, &t, map, 14, 1, &pixel) && pixel == 0xff333333);
    assert(sx7_fetch(&mem, &t, map, 15, 1, &pixel) && pixel == 0xffbb1111);
    t.nearest = false;
    ram[(TEX + 4092) / 4] = 0xffff0000;
    assert(sx7_sample(&mem, &t, map, 15.0f / 16, 0.75f, &pixel) && pixel == 0x80808080);
    for (unsigned stride = 30; stride <= 33; stride++) {
        desc[0] = 0x10 | stride << 16;
        assert(sx7_texture(&mem, ROOT, TEX, &t) == (stride == 32));
    }
    desc[0] = 0x10 | (34u << 16);
    assert(sx7_texture(&mem, ROOT, TEX, &t) && t.pitch == 17);
    assert(!sx7_map_texture(&mem, &t, ROOT, map));
    desc[0] = 0x3f | (32u << 16);
    assert(!sx7_texture(&mem, ROOT, TEX, &t));

    /* A tiled sub-image occupies a whole 16 by 16 block. */
    memset(desc, 0, 32);
    desc[0] = 0x10;
    set(desc, 86, 13, 13);
    set(desc, 99, 13, 10);
    set(desc, 205, 2, 3);
    set(desc, 222, 16, (TEX + 3584) >> 6);
    assert(sx7_texture(&mem, ROOT, TEX, &t) && t.pitch == 16 && t.tiled);
    assert(sx7_map_texture(&mem, &t, ROOT, map));
    for (unsigned y = 0; y < t.height; y++) {
        for (unsigned x = 0; x < t.width; x++) {
            unsigned index = sx7_texel(x, y);
            ram[(TEX + 3584) / 4 + index / 2] = 0xa52bu << ((index & 1) * 16);
            assert(sx7_fetch(&mem, &t, map, x, y, &pixel) && pixel == 0xaa5522bb);
        }
    }
}

static void texture_formats(void)
{
    static const struct {
        unsigned format, bytes, raw;
        uint32_t expected;
    } cases[] = {
        {SX7_TEX_L8, 1, 0x81, 0xff818181},
        {SX7_TEX_A8, 1, 0x81, 0x81000000},
        {SX7_TEX_I8, 1, 0x81, 0x81818181},
        {SX7_TEX_BGR565, 2, 0xf800, 0xffff0000},
        {SX7_TEX_BGR565, 2, 0x07e0, 0xff00ff00},
        {SX7_TEX_BGR565, 2, 0x0410, 0xff008284},
        {SX7_TEX_BGRA5551, 2, 0xfc00, 0xffff0000},
        {SX7_TEX_BGRA5551, 2, 0x03ff, 0x0000ffff},
        {SX7_TEX_BGRA4444, 2, 0xfedc, 0xffeeddcc},
        {SX7_TEX_L8A8, 2, 0x569a, 0x569a9a9a},
        {SX7_TEX_L16, 2, 0xff80, 0xffffffff},
        {SX7_TEX_A16, 2, 0x8000, 0x80000000},
        {SX7_TEX_I16, 2, 0x7fff, 0x7f7f7f7f},
        {SX7_TEX_RGBA8888, 4, 0x28485868, 0x28485868},
        {SX7_TEX_RGBX8888, 4, 0x28485868, 0xff485868},
    };
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TEX / 4] = TEX + 64;
    uint32_t *desc = ram + (TEX + 64) / 4;
    set(desc, 86, 13, 8);
    set(desc, 99, 13, 1);
    set(desc, 222, 16, (TEX + 4032) >> 6);
    set(desc, 125, 16, 0xffff);
    set(desc, 141, 16, 0x8080);
    set(desc, 173, 16, 0xffff);
    set(desc, 77, 3, SX7_BORDER);
    set(desc, 80, 3, SX7_MIRROR);
    uint32_t map[1], pixel;
    SX7Texture t;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        unsigned size = cases[i].bytes;
        desc[0] = cases[i].format;
        assert(sx7_texture(&mem, ROOT, TEX, &t) && t.texel_bytes == size);
        assert(t.border == 0xffff8000 && t.wrap[0] == SX7_BORDER && t.wrap[1] == SX7_MIRROR);
        assert(sx7_map_texture(&mem, &t, ROOT, map));
        for (unsigned x = 0; x < 8; ++x) {
            unsigned offset = TEX + 4032 + x * size;
            ram[offset / 4] = cases[i].raw << (8 * (offset & 3));
            assert(sx7_fetch(&mem, &t, map, x, 0, &pixel));
            assert(pixel == cases[i].expected);
        }
    }
    desc[0] = SX7_TEX_A8 | (1 << 10);
    assert(!sx7_texture(&mem, ROOT, TEX, &t));
    desc[0] = SX7_TEX_RGBA8888;
    desc[1] = 1 << 9;
    assert(!sx7_texture(&mem, ROOT, TEX, &t));
    desc[1] = 1 << 20;
    assert(!sx7_texture(&mem, ROOT, TEX, &t));
}

static void mip_address(uint32_t *desc, unsigned level, uint32_t addr)
{
    unsigned bit = 222 + 26 * level;
    set(desc, bit, 16, (addr >> 6) & 65535);
    set(desc, bit + 16, 10, addr >> 22);
}

static void pp_lod(SX7Draw *d);

static void mipmaps(bool tiled)
{
    /* Distinct solid colors in three non-contiguous virtual images. The
     * smaller images share a physical page in reverse address order. */
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 7;
    ram[TABLE / 4 + 6] = 0x5000 | 7;
    ram[TABLE / 4 + 8] = 0x4000 | 7;
    ram[TEX / 4] = TEX + 64;
    uint32_t *desc = ram + (TEX + 64) / 4;
    desc[0] = SX7_TEX_RGBA8888;
    desc[1] = 32 << 20;
    desc[2] = 4096 | 2048;
    set(desc, 86, 13, 16);
    set(desc, 99, 13, 16);
    set(desc, 205, 2, tiled ? 3 : 0);
    mip_address(desc, 0, 0x6000);
    mip_address(desc, 1, 0x8400);
    mip_address(desc, 2, 0x8000);
    for (unsigned i = 0; i < 256; i++) {
        ram[0x5000 / 4 + i] = 0xffff0000;
        ram[0x4400 / 4 + i] = 0xff00ff00;
        ram[0x4000 / 4 + i] = 0xff0000ff;
    }
    SX7Draw *d = &raster.draws[0];
    *d = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .clip = {0, 0, 16, 16},
                   .fragment = SX7_FS_SAMPLE, .uniform = {[4] = 1}};
    raster.count = 1;
    pass = (SX7Pass){.directory = ROOT, .remaining = 1, .width = 16, .height = 16};
    static const struct {
        float u, v;
        int bias;
        unsigned min, max;
        bool linear;
        uint32_t color;
    } cases[] = {
        {1, 1, 0, 0, 32, false, 0xffff0000},
        {2, 1, 0, 0, 32, false, 0xff00ff00},
        {1, 4, 0, 0, 32, false, 0xff0000ff},
        {2, 4, 0, 0, 32, true, 0xff0000ff},
        {1, 1, 8, 0, 32, true, 0xff808000},
        {1, 2, -8, 0, 32, true, 0xff808000},
        {4, 4, -12, 0, 32, true, 0xff00bf40},
        {1, 1, -16, 24, 32, true, 0xff008080},
        {8, 1, 8, 0, 16, true, 0xff00ff00},
        {4, 1, 8, 0, 20, true, 0xff00bf40},
        {1, 1, 7, 0, 32, false, 0xffff0000},
        {1, 1, 9, 0, 32, false, 0xff00ff00},
    };
    for (unsigned k = 0; k < sizeof(cases) / sizeof(*cases); ++k) {
        set(desc, 44, 8, cases[k].min);
        set(desc, 52, 8, cases[k].max);
        set(desc, 60, 9, cases[k].bias & 511);
        set(desc, 73, 2, cases[k].linear ? 3 : 0);
        assert(sx7_texture(&mem, ROOT, TEX, &d->texture));
        assert(d->texture.lod_bias == cases[k].bias);
        for (unsigned i = 0; i < 4; i++) {
            float x = i == 1 || i == 2, y = i >= 2;
            d->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0.5f, 1}};
            d->vertices[i].varying[0] = (SX7Vec){{cases[k].u * x, cases[k].v * y, 0, 0}};
        }
        assert(render(0));
        for (unsigned i = 0; i < 256; ++i) {
            assert(pass.pixels[i] == cases[k].color);
        }
        compare_triangles();
    }
    pp_lod(d);
    /* Vary each texel to catch accidental reuse of coordinates, row
     * weights or page offsets between levels. Compare the fast spans
     * against two independent triangles, including reversed coordinates. */
    for (unsigned level = 0; level < 3; ++level) {
        unsigned base = level == 0 ? 0x5000 : level == 1 ? 0x4400 : 0x4000;
        for (unsigned y = 0; y < (16u >> level); ++y) {
            for (unsigned x = 0; x < (16u >> level); ++x) {
                unsigned i = tiled ? sx7_texel(x, y) : y * 16 + x;
                ram[base / 4 + i] = 0x80314200u * (level + 1) + y * 17891u + x * 927391u;
            }
        }
    }
    d->texture.lod_bias = 4;
    d->texture.nearest = d->texture.min_nearest = false;
    d->clip = (SX7Scissor){1, 2, 15, 13};
    for (unsigned mode = SX7_REPEAT; mode <= SX7_MIRROR; mode++) {
        d->texture.wrap[0] = d->texture.wrap[1] = mode;
        d->texture.border = 0x4000ff80;
        for (unsigned bits = 0; bits < 16; ++bits) {
            d->texture.mip_linear = bits & 1;
            d->blend = bits & 2 ? SX7_OVER : SX7_REPLACE;
            d->uniform[4] = bits & 4 ? 0.75f : 1.0f;
            d->fragment = bits & 8 ? SX7_FS_RGB : SX7_FS_SAMPLE;
            for (unsigned i = 0; i < 4; ++i) {
                float u = i == 1 || i == 2 ? 1.5f : -0.5f, v = i >= 2 ? -0.25f : 1.25f;
                d->vertices[i].varying[0] = (SX7Vec){{u, v, 0, 0}};
            }
            compare_triangles();
            mem.page = NULL;
            compare_triangles();
            mem.page = read_page;
        }
    }
    /* Refuse an inaccessible image before publishing any pixels, even
     * when the current footprint would only read the base image. */
    ram[TABLE / 4 + 8] = 0;
    assert(!render(0) && !pass.pixels);
    set(desc, 73, 2, 2);
    assert(!sx7_texture(&mem, ROOT, TEX, &d->texture));
    set(desc, 73, 2, 0);
    set(desc, 44, 8, 48);
    assert(!sx7_texture(&mem, ROOT, TEX, &d->texture));
    set(desc, 44, 8, 0);
    set(desc, 52, 8, 160);
    set(desc, 86, 13, 1024);
    for (unsigned i = 0; i < SX7_LEVEL_ADDRESSES; ++i) {
        mip_address(desc, i, 0x14000000 + 0x406080u * i);
    }
    assert(sx7_texture(&mem, ROOT, TEX, &d->texture));
    for (unsigned i = 1; i < SX7_LEVEL_ADDRESSES; ++i) {
        assert(d->texture.mip[i - 1] == 0x14000000 + 0x406080u * i);
    }
    set(desc, 52, 8, 161);
    assert(!sx7_texture(&mem, ROOT, TEX, &d->texture));
    set(desc, 52, 8, 160);
    mip_address(desc, 10, 0);
    assert(!sx7_texture(&mem, ROOT, TEX, &d->texture));
}

/* Index bytes may cross a virtual page boundary or begin inside a word. */
static void element_stream(void)
{
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = 0x5000 | 7;
    ram[TABLE / 4 + 4] = TEX | 7;
    uint16_t *out = raster.elements;
    const SX7Ranges three = {{{0, 3, 0}}, 1, 3}, four = {{{0, 4, 0}}, 1, 4};
    for (unsigned bytes = 1; bytes <= 4; bytes *= 2) {
        unsigned start = bytes == 1 ? 40 : bytes == 2 ? 256 : 0x123456;
        uint32_t values[] = {start + 1, start, start + 3, start + 2};
        for (unsigned j = 0; j < 4; ++j) {
            unsigned offset = j ? TEX + bytes * (j - 1) : 0x6000 - bytes;
            memcpy((uint8_t *)ram + offset, values + j, bytes);
        }
        assert(sx7_elements(&mem, ROOT, 0x4000 - bytes, bytes, start, 4, &four, out));
        for (unsigned j = 0; j < 4; ++j) {
            assert(out[j] == values[j] - start);
        }
        assert(!sx7_elements(&mem, ROOT, 0x4000 - bytes, bytes, start + 1, 4, &four, out));
        assert(!sx7_elements(&mem, ROOT, 0x4000 - bytes, bytes, start, 4, &three, out));
        ram[TABLE / 4 + 4] = TEX | 1; /* second page lacks read permission */
        assert(!sx7_elements(&mem, ROOT, 0x4000 - bytes, bytes, start, 4, &four, out));
        ram[TABLE / 4 + 4] = TEX | 7;
    }
    assert(!sx7_elements(&mem, ROOT, 0x3fff, 2, 0, 4, &four, out));
    assert(!sx7_elements(&mem, ROOT, 0x3ffe, 4, 0, 4, &four, out));
    assert(!sx7_elements(&mem, ROOT, 0xfffffffc, 4, 0, 4, &four, out));
    assert(!sx7_elements(&mem, ROOT, 0, 0, 0, 4, &three, out));
    assert(!sx7_elements(&mem, ROOT, 0, 0, 0, SX7_ELEMENT_LIMIT + 1, &four, out));

    /* Three ranges with gaps. An index finds its place in any order. Its
     * neighbors on both sides of a range have no vertex. */
    const SX7Ranges split = {{{0, 2, 0}, {10, 1, 2}, {300, 3, 3}}, 3, 6};
    const uint16_t order[] = {402, 100, 110, 400, 101, 401};
    const uint16_t want[] = {5, 0, 2, 3, 1, 4};
    memcpy(ram + TEX / 4, order, sizeof(order));
    assert(sx7_elements(&mem, ROOT, 0x4000, 2, 100, 6, &split, out));
    assert(!memcmp(out, want, sizeof(want)));
    const uint16_t gaps[] = {99, 102, 109, 111, 399, 403, 65535};
    for (unsigned i = 0; i < sizeof(gaps) / sizeof(gaps[0]); ++i) {
        ram[TEX / 4] = gaps[i];
        bool between = gaps[i] > 100 && gaps[i] < 402;
        assert(sx7_elements(&mem, ROOT, 0x4000, 2, 100, 1, &split, out) == between);
        assert(!between || out[0] == SX7_VERTEX_LIMIT);
    }
}

/* Compare every triangle in the packed draw stream with its original
 * winding, including the odd triangles of strips and trailing singles. */
static void topology(void)
{
    const SX7Draw state = {.clip = {8, 7, 14, 15}};
    for (unsigned i = 0; i < 68; ++i) {
        raster.transformed[i].position.c[0] = i;
        raster.elements[i] = i;
    }
    for (unsigned mode = 4; mode <= 6; ++mode) {
        for (unsigned count = 3; count < 68; count += mode == 4 ? 3 : 1) {
            raster.count = 0;
            assert(sx7_assemble(&raster, &state, mode, count));
            unsigned seen = 0;
            for (unsigned j = 0; j < raster.count; ++j) {
                SX7Draw *d = &raster.draws[j];
                assert(d->clip.top == 7 && d->clip.right == 14);
                for (unsigned t = 0; t < 6; t += 3) {
                    const uint16_t *k = d->indices + t;
                    if (t && !k[0] && !k[1] && !k[2]) {
                        continue;
                    }
                    unsigned first = mode == 4 ? seen * 3 : seen;
                    unsigned a = mode == 6 ? 0 : first, b = first + 1;
                    bool reverse = mode == 5 && (seen % 2);
                    assert(d->vertices[k[0]].position.c[0] == (reverse ? b : a));
                    assert(d->vertices[k[1]].position.c[0] == (reverse ? a : b));
                    assert(d->vertices[k[2]].position.c[0] == first + 2);
                    ++seen;
                }
            }
            assert(seen == (mode == 4 ? count / 3 : count - 2));
        }
    }
    assert(!sx7_assemble(&raster, &state, 3, 4));
    assert(!sx7_assemble(&raster, &state, 4, 5));
    assert(!sx7_assemble(&raster, &state, 6, 2));
    raster.elements[0] = SX7_VERTEX_LIMIT + 1;
    assert(!sx7_assemble(&raster, &state, 4, 3));
    raster.elements[0] = 0;
    raster.count = SX7_DRAW_LIMIT - 1;
    assert(!sx7_assemble(&raster, &state, 4, 6));
    assert(raster.count == SX7_DRAW_LIMIT);
}

static void check_square(uint32_t *gp, uint32_t *pp, uint32_t target, bool half)
{
    memset(ram + target / 4, 0, 1024);
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    assert(render(0));
    assert(!ram[target / 4] && clear_tiles(&mem, &pass, ROOT, pp));
    assert(!pass.remaining);
    for (unsigned i = 0; i < 256; i++) {
        unsigned x = i % 16, y = i / 16;
        bool covered = x >= 4 && x <= 12 && y >= 2 && y <= 11 && (!half || x >= y);
        assert(ram[target / 4 + i] == (covered ? 0xffff8000 : 0));
    }
}

/* Construct a 16x16 render pass entirely in synthetic translated memory.
 * One vertex instruction copies four components, one PP instruction moves
 * uniform 0 to all channels. Only the scissored region should change. */
static void draw_pass(void)
{
    enum {
        VS = TEX, PLBU = TEX + 128, LISTS = TEX + 256, ATTR = TEX + 272,
        VARY = TEX + 288, POS = TEX + 320, IN = TEX + 384, INDICES = TEX + 448,
        SHADER = TEX + 480, STATE = TEX + 512, FRAGMENT = TEX + 576,
        UNIFORMS = TEX + 608, COLOR = TEX + 640, STREAM = TEX + 672,
        TARGET = TEX + 1024, LIST = TEX + 2048
    };
    const uint32_t vs[] = {
        COLOR, 0x30010000, SHADER, 0x40010000, 0, 0x10000040, 0, 0x10000042,
        3, 0x10000041, ATTR, 0x20020000, VARY, 0x20020008, 0x04000001, 0,
        0, 0x60000000, 0x18000, 0x50000000
    };
    const uint32_t plbu[] = {
        512, 0x1000010b, 0, 0x1000010c, 0, 0x10000109, 1, 0x30000000, LISTS, 0x28000001,
        0, 0x10000107, 0x41800000, 0x10000108, 0, 0x10000105, 0x41800000, 0x10000106,
        0x2600, 0x1000010b, STATE, 0x80000000 | (POS >> 4),
        (11u << 15) | 2, 0x70000001 | (12 << 13), POS, 0x10000100,
        INDICES, 0x10000101, 0x06000000, 0x00240000, 0, 0x50000000
    };
    uint32_t gp[] = {VS, VS + sizeof(vs), PLBU, PLBU + sizeof(plbu), LIST, LIST + 512};
    uint32_t pp[256] = {[0] = STREAM, [10] = 15, [11] = 15, [64] = 2, [65] = TARGET,
                        [66] = 3, [69] = 8};
    const uint32_t stream[] = {0, 0xb8000000, 0xe0000002 | (LIST >> 3), 0xb0000000, 0, 0xbc000000};
    const float points[][4] = {{0, 0, 0, 1}, {16, 0, 0, 1}, {16, 16, 0, 1}, {0, 16, 0, 1}};
    const uint16_t indices[] = {0, 1, 2, 0, 2, 3};
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 7;
    memcpy(ram + VS / 4, vs, sizeof(vs));
    memcpy(ram + PLBU / 4, plbu, sizeof(plbu));
    memcpy(ram + STREAM / 4, stream, sizeof(stream));
    memcpy(ram + IN / 4, points, sizeof(points));
    memcpy(ram + INDICES / 4, indices, sizeof(indices));
    ram[LISTS / 4] = LIST;
    ram[ATTR / 4] = IN;
    ram[ATTR / 4 + 1] = 0x8003;
    ram[VARY / 4] = POS;
    ram[VARY / 4 + 1] = 0x8020;
    uint32_t *v = ram + SHADER / 4;
    set(v, 62, 1, 1);
    set(v, 94, 1, 1);
    set(v, 99, 1, 1);
    set(v, 106, 5, 21);
    set(v, 111, 5, 21);
    for (unsigned i = 0; i < 4; i++) {
        unsigned start = i < 2 ? 22 + i * 10 : (i - 2) * 10;
        set(v, start, 5, i);
        set(v, start + 5, 5, 22); /* add zero or multiply by one */
        set(v, 71 + 3 * i, 3, i);
    }
    ram[STATE / 4 + 2] = 0xfc3b1ad2;
    ram[STATE / 4 + 3] = 0x3e;
    ram[STATE / 4 + 5] = ram[STATE / 4 + 6] = 7;
    ram[STATE / 4 + 8] = 0xf807;
    ram[STATE / 4 + 9] = FRAGMENT | 4;
    ram[STATE / 4 + 11] = UNIFORMS;
    ram[UNIFORMS / 4] = COLOR;
    ram[COLOR / 4] = 0x38003c00;     /* red 1, green 0.5 */
    ram[COLOR / 4 + 1] = 0x3c000000; /* blue 0, alpha 1 */
    uint32_t *fs = ram + FRAGMENT / 4;
    set(fs, 0, 5, 4);
    set(fs, 5, 1, 1);
    set(fs, 7, 12, (1 << 2) | (1 << 5)); /* uniform load and vector accumulator */
    set(fs, 42, 2, 2);
    set(fs, 73, 4, 15);
    set(fs, 77, 8, 0xe4);
    set(fs, 105, 4, 15);
    set(fs, 111, 5, 31);
    check_square(gp, pp, TARGET, false);
    /* The stock driver can emit render state and a setup for a draw it
     * abandons, render state first, before the setup of the real draw.
     * Abandoned or unused state must not change the result. */
    enum { ABANDONED = TEX + 2560 };
    const uint32_t abandoned[] = {
        512, 0x1000010b, 0, 0x1000010c, 0, 0x10000109, 1, 0x30000000, LISTS, 0x28000001,
        0, 0x10000107, 0x41800000, 0x10000108, 0, 0x10000105, 0x41800000, 0x10000106,
        STATE, 0x80000000 | (POS >> 4), 512, 0x1000010b, 0, 0x1000010a, INDICES, 0x10000101,
        POS, 0x10000100, 0x2600, 0x1000010b, STATE, 0x80000000 | (POS >> 4),
        (11u << 15) | 2, 0x70000001 | (12 << 13), POS, 0x10000100,
        INDICES, 0x10000101, 0x06000000, 0x00240000, 512, 0x1000010b, 0, 0x50000000
    };
    memcpy(ram + ABANDONED / 4, abandoned, sizeof(abandoned));
    uint32_t again[] = {VS, VS + sizeof(vs), ABANDONED, ABANDONED + sizeof(abandoned), LIST, LIST + 512};
    check_square(again, pp, TARGET, false);
    /* A draw that uses the unknown setup value still fails. */
    ram[ABANDONED / 4 + 28] = 512;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, again));
    uint32_t *cmd = ram + PLBU / 4;
    /* The PP writes a second, tiled Z24/S8 surface. An overlapping
     * destination must fail before either surface changes. */
    enum { DEPTH = TEX + 3072 };
    uint32_t zpp[256];
    memcpy(zpp, pp, sizeof(zpp));
    zpp[4] = 0xffffff;
    zpp[5] = 0x32;
    zpp[128] = 1;
    zpp[129] = TARGET;
    zpp[130] = 15;
    zpp[132] = 2;
    zpp[133] = 1;
    ram[STATE / 4 + 3] = 0x33;
    ram[STATE / 4 + 5] = ram[STATE / 4 + 6] = 0xff590207;
    ram[STATE / 4 + 7] = 0xffff;
    memset(ram + TARGET / 4, 0xcd, 1024);
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    assert(sx7_render(&mem, &pass, &raster, zpp));
    assert(!clear_tiles(&mem, &pass, ROOT, zpp));
    assert(ram[TARGET / 4 + 4 * 16 + 4] == 0xcdcdcdcd && pass.remaining == 1);
    zpp[129] = DEPTH;
    assert(clear_tiles(&mem, &pass, ROOT, zpp));
    for (unsigned i = 0; i < 256; ++i) {
        unsigned x = i % 16, y = i / 16;
        bool covered = x >= 4 && x <= 12 && y >= 2 && y <= 11;
        assert(ram[DEPTH / 4 + sx7_texel(x, y)] == (covered ? 0x59000000 : 0x32ffffff));
        assert(ram[TARGET / 4 + i] == (covered ? 0xffff8000 : 0));
    }
    ram[STATE / 4 + 3] = 0x3e;
    ram[STATE / 4 + 5] = ram[STATE / 4 + 6] = 7;
    ram[STATE / 4 + 7] = 0;
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && !pass.depth_pixels);
    /* Alternate winding across a shared diagonal. Neither face selection
     * may be lost to the solid rectangle shortcut. */
    for (unsigned mask = 0; mask < 4; ++mask) {
        cmd[18] = 0x2600 | (mask << 17);
        const uint16_t faces[] = {0, 1, 2, 0, 3, 2};
        memcpy(ram + INDICES / 4, faces, sizeof(faces));
        assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));
        assert(render(0));
        for (unsigned y = 2; y < 12; ++y) {
            for (unsigned x = 4; x <= 12; ++x) {
                unsigned face = x >= y ? 1 : 2;
                assert(raster.pixels[16 * y + x] == (mask & face ? 0 : 0xffff8000));
            }
        }
    }
    static const uint8_t sequence[][6] = {{0, 1, 2, 0, 2, 3}, {0, 1, 3, 2}, {0, 1, 2, 3}};
    for (unsigned bytes = 1; bytes <= 4; bytes *= 2) {
        unsigned start = bytes == 1 ? 20 : bytes == 2 ? 400 : 0x123456;
        cmd[18] = 0x2200 | (bytes << 9);
        cmd[26] = INDICES + (bytes & 3);
        for (unsigned mode = 4; mode <= 6; mode++) {
            unsigned count = mode == 4 ? 6 : 4;
            for (unsigned i = 0; i < count; ++i) {
                uint32_t index = start + sequence[mode - 4][i];
                memcpy((uint8_t *)ram + cmd[26] + bytes * i, &index, bytes);
            }
            cmd[28] = (count << 24) | start;
            cmd[29] = 0x200000 | (mode << 16);
            check_square(gp, pp, TARGET, false);
            cmd[18] |= 0x40000;
            check_square(gp, pp, TARGET, false); /* a strip preserves the facing */
            cmd[18] &= ~0x40000u;
            if (mode == 4) {
                cmd[28] = (3u << 24) | start;
                check_square(gp, pp, TARGET, true);
            }
        }
    }
    /* The first attribute is already based at vertex 7 for draw-arrays. */
    const uint32_t prefix[] = {0x28000, 0x50000000, 1, 0x50000000};
    const uint32_t array[] = {
        0x10002, 0x60000000, 0x2200, 0x1000010b, STATE, 0x80000000 | (POS >> 4),
        plbu[22], plbu[23], 0x04000007, 0x00060000, 0x10001, 0x60000000, 0, 0x50000000
    };
    memcpy(cmd + 18, array, sizeof(array));
    memcpy(ram + VS / 4, prefix, sizeof(prefix));
    memcpy(ram + VS / 4 + 4, vs, sizeof(vs));
    ram[VS / 4 + 18] = 0x04000000;
    ram[VS / 4 + 22] = 0;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp)); /* truncated VS */
    gp[1] += sizeof(prefix);
    check_square(gp, pp, TARGET, false);
    cmd[28] = 0;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    cmd[28] = 0x10001;
    ram[VS / 4] = 0;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    gp[1] -= sizeof(prefix);
    memcpy(cmd, plbu, sizeof(plbu));
    memcpy(ram + VS / 4, vs, sizeof(vs));
    memcpy(ram + INDICES / 4, indices, sizeof(indices));
    /* A VS list may jump over unmapped pages in either direction. */
    enum { JUMP = TEX + 2048, NEXT = TEX + 0x180000 };
    ram[TABLE / 4 + (NEXT >> 12)] = TEX | 7;
    ram[JUMP / 4] = NEXT;
    ram[JUMP / 4 + 1] = 0xf0000000;
    gp[0] = JUMP;
    gp[1] = NEXT + sizeof(vs);
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    ram[JUMP / 4] = JUMP;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    ram[JUMP / 4] = NEXT + 4;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    ram[JUMP / 4] = NEXT;
    gp[1] -= 8;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    gp[1] = VS + sizeof(vs);
    ram[JUMP / 4] = VS;
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    gp[0] = VS;
    set(fs, 111, 5, 24); /* not an accumulator operation */
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_SHADER);
    set(fs, 111, 5, 31);
    ram[INDICES / 4] = 4;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));

    /* Two disjoint quads in one draw, as used by the setup compositor.
     * The second pair uses absolute indices 4 through 7. */
    const float pair[][4] = {
        {0, 0, 0, 1}, {7, 0, 0, 1}, {7, 16, 0, 1}, {0, 16, 0, 1},
        {10, 0, 0, 1}, {16, 0, 0, 1}, {16, 16, 0, 1}, {10, 16, 0, 1}
    };
    const uint16_t order[] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    ram[ATTR / 4] = TEX + 2560;
    memcpy(ram + (TEX + 2560) / 4, pair, sizeof(pair));
    memcpy(ram + INDICES / 4, order, sizeof(order));
    ram[PLBU / 4 + 28] = 0x0c000000;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp)); /* still only four vertices */
    ram[VS / 4 + 14] = 0x08000001;
    memset(ram + TARGET / 4, 0, 1024);
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.count == 2);
    assert(render(0));
    assert(clear_tiles(&mem, &pass, ROOT, pp));
    for (unsigned i = 0; i < 256; i++) {
        unsigned x = i % 16, y = i / 16;
        bool covered = ((x >= 4 && x < 7) || (x >= 10 && x <= 12)) && y >= 2 && y <= 11;
        assert(ram[TARGET / 4 + i] == (covered ? 0xffff8000 : 0));
    }
    ram[INDICES / 4 + 3] = 0x00050003; /* valid cross-quad reference */
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.count == 3);
    const SX7Draw *second = &raster.draws[1];
    assert(second->vertices[second->indices[0]].position.c[0] == 0);
    assert(second->vertices[second->indices[0]].position.c[1] == 16);
    ram[INDICES / 4 + 3] = 0x00050008; /* beyond the entire vertex stream */
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));
}

static void interpolated_edges(void)
{
    SX7Vertex a = {0}, b = {0}, c = {0};
    /* Exercise every distance as the limiting one, with nonuniform
     * weights, clipped values and unordered comparisons. */
    for (unsigned n = 0; n < 8; n++) {
        for (int i = -512; i <= 1536; i++) {
            float fa = i + 513, fb = 9, fc = 2201 - fa;
            float area = fa + fb + fc, want = 1;
            for (unsigned j = 0; j < 8; ++j) {
                float x = j == n ? i / 991.0f : 2.0f;
                float y = j == (n + 1) % 8 ? NAN : 1.0f;
                float z = j == n ? i / 1023.5f : 1.2f;
                a.varying[j / 4].c[j % 4] = x;
                b.varying[j / 4].c[j % 4] = y;
                c.varying[j / 4].c[j % 4] = z;
                float d = (x * fa + y * fb + z * fc) / area;
                if (d < want) {
                    want = d;
                }
            }
            assert(sx7_edge_coverage(&a, &b, &c, fa, fb, fc, area) == fmaxf(0, want));
        }
    }
}

static void overlapping_jobs(void)
{
    static SX7Batch queue[SX7_PENDING];
    uint32_t gp[] = {0, 0, TEX + 128, TEX + 208};
    uint32_t pp[] = {TEX};
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 7;
    ram[(TEX + 160) / 4] = TEX + 256;
    ram[TEX / 4 + 1] = 0xb8000001;
    for (unsigned i = 0; i < SX7_PENDING; ++i) {
        ram[(TEX + 256) / 4] = 0x4000 + i * 1024;
        assert(sx7_batch_room(queue));
        SX7Batch *batch = sx7_batch(&mem, queue, ROOT, gp, false);
        assert(batch == &queue[i]);
        SX7Pass *p = &batch->pass;
        batch->order = 10 + i;
        p->directory = ROOT;
        p->rows = 1;
        p->columns = p->blocks = p->stride = p->remaining = 2;
        p->lists[0] = ram[(TEX + 256) / 4];
        p->lists[1] = p->lists[0] + 512;
    }
    assert(!sx7_batch_room(queue));
    /* The block table is in the first buffer of the primitive list. The
     * list itself can end in another one at a lower address. */
    const uint32_t ends[] = {TEX + 168, TEX + 160, TEX + 128, 8};
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t moved[] = {0, 0, TEX + 128, ends[i]};
        assert(sx7_batch(&mem, queue, ROOT, moved, false) == (i == 0 || i == 3 ? &queue[SX7_PENDING - 1] : NULL));
    }
    ram[(TEX + 256) / 4] = 0x8000;
    assert(!sx7_batch(&mem, queue, ROOT, gp, false));
    /* PPs naming a nonzero block of any preceding GP must find that
     * batch even with a full queue. Reject bad markers and unknown lists. */
    for (unsigned i = 0; i < SX7_PENDING; ++i) {
        ram[TEX / 4 + 2] = 0xe0000002u | (queue[i].pass.lists[1] >> 3);
        assert(sx7_batch(&mem, queue, ROOT, pp, true) == &queue[i]);
        ram[TEX / 4 + 2] ^= 4;
        assert(!sx7_batch(&mem, queue, ROOT, pp, true));
    }
    ram[TEX / 4 + 2] ^= 4;
    ram[TEX / 4 + 1] = 0xb8000002;
    assert(!sx7_batch(&mem, queue, ROOT, pp, true));
    ram[TEX / 4 + 1] = 0xb8000001;
    /* If an abandoned pass used the same memory, the newer one counts. */
    queue[0].pass.lists[1] = queue[SX7_PENDING - 1].pass.lists[1];
    assert(sx7_batch(&mem, queue, ROOT, pp, true) == &queue[SX7_PENDING - 1]);
    queue[0].order = 20;
    assert(sx7_batch(&mem, queue, ROOT, pp, true) == queue);
    queue[1].pass.remaining = 0;
    assert(sx7_batch_room(queue) && sx7_batch(&mem, queue, ROOT, gp, false) == &queue[1]);
    ram[(TEX + 256) / 4] = queue[2].pass.lists[0];
    assert(sx7_batch(&mem, queue, ROOT, gp, false) == &queue[2]);
    /* An application that ended during a frame leaves a part of it. */
    queue[2].pass.remaining = 1;
    assert(sx7_batch(&mem, queue, ROOT, gp, false) == &queue[2]);
    /* Another application can use the same addresses. */
    queue[2].pass.directory = TABLE;
    assert(sx7_batch(&mem, queue, ROOT, gp, false) == &queue[1]);
    queue[1].pass.remaining = 2;
    sx7_batch_forget(queue);
    for (unsigned i = 0; i < SX7_PENDING; ++i) {
        assert(!queue[i].pass.remaining == (i == 1));
    }
}

#include "sx7a_fragments.h"

int main(void)
{
    vertex();
    vertex_loop();
    quad();
    rectangles();
    solid_edge_rectangles();
    rectangle_textures();
    split_sampler();
    split_packed();
    gradients();
    blending();
    combined_spans();
    combined_rectangles();
    depth_stencil();
    shade_spans();
    sampler();
    packed_attributes();
    tinted_mask();
    packed_expansion();
    packed_textures();
    texture_formats();
    mipmaps(false);
    mipmaps(true);
    element_stream();
    topology();
    draw_pass();
    interpolated_edges();
    overlapping_jobs();
    touched_tiles();
    pp_arithmetic();
    pp_chain();
    pp_branch();
    pp_sampling();
    pp_rgba();
    for (SX7Fragment type = SX7_FS_SOLID; type < SX7_FS_PROGRAM; type++) {
        pp_equivalence(type);
    }
    uint32_t bad[256] = {0};
    assert(!prepare_tiles(&mem, &pass, ROOT, bad));
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, bad));
    assert(!clear_tiles(&mem, &pass, ROOT, bad));
    return 0;
}
