/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic passes and textures of up to 4096 x 4096 pixels, the limit of
 * the Mali-400's tile grid (hardware/lumo-tiles.h, lumo-raster.h,
 * lumo-writeback.h and lumo-texture.h).
 *
 * The small test RAM of sx7a_jobs.h holds the command list and the shaders.
 * large_word() computes the rest from the address: page tables, the tile
 * stream and texture contents that change every KiB. The write-back
 * callbacks collect color and depth in one host array of 128 MiB. No GPU
 * or firmware is involved. */
#include "sx7a_jobs.h"

enum { SIDE = 4096, PIXELS = SIDE * SIDE, TILES = PIXELS / 256, SHADES = 61 };
/* Guest addresses. The page tables map each of these buffers to itself. */
enum { COLOR = 0x10000000, DEPTH = 0x14000000, STREAM = 0x18000000, TEXTURE = 0x1c000000, MAPS = 0x30000000 };
enum { STEP_X = 3, STEP_Y = 4, CLEAR = 0xff000000, CLEAR_DEPTH = 0x5a123456 };

static uint32_t target[2 * PIXELS], shades[SHADES][1024];
static unsigned written;

/* Neighboring pages differ, and so do the four quarters of each page. */
static uint32_t shade_at(uint32_t address)
{
    return CLEAR | (address / 1024 % SHADES + 1) * 0x010203;
}

static bool large_word(void *opaque, uint32_t p, uint32_t *value)
{
    if (p >= MAPS) {
        *value = (COLOR + (p - MAPS) * 1024) | 7;
    } else if (p >= TEXTURE) {
        *value = shade_at(p);
    } else if (p >= STREAM) {
        unsigned tile = (p - STREAM) / 16, x = tile % 256, y = tile / 256;
        unsigned block = (y >> STEP_Y) * 32 + (x >> STEP_X);
        const uint32_t command[] = {0, 0xb8000000 | y << 8 | x, 0xe0000002 | (LIST + 32 * block) >> 3, 0xb0000000};
        *value = tile < TILES ? command[p % 16 / 4] : p % 16 == 4 ? 0xbc000000 : 0;
    } else {
        return read_word(opaque, p, value);
    }
    return true;
}

static const uint8_t *large_page(void *opaque, uint32_t p)
{
    assert(opaque == ram && p >= TEXTURE && p < MAPS && !(p % 4096));
    return (const uint8_t *)shades[p / 4096 % SHADES];
}

static bool write_span(void *opaque, uint32_t p, const uint32_t *value, unsigned n)
{
    assert(opaque == ram && p >= COLOR && !(p % 4) && p % 4096 + 4 * n <= 4096);
    memcpy(&target[(p - COLOR) / 4], value, 4 * n);
    written += n;
    return p < STREAM;
}

static bool write_words(void *opaque, uint32_t p, uint32_t value, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) {
        assert(write_span(opaque, p + 4 * i, &value, 1));
    }
    return true;
}

static void start(void)
{
    begin(1);
    for (unsigned i = 0; i < 128; ++i) {
        ram[ROOT / 4 + (COLOR >> 22) + i] = (MAPS + 4096 * i) | 1;
    }
    for (unsigned i = 0; i < 4096; ++i) {
        ram[MANY / 4 + i] = LIST + 32 * i;
    }
    mem = (SX7Memory){large_word, write_words, ram, write_span, NULL, NULL};
    memset(target, 0, sizeof(target));
    written = 0;
}

/* Write a frame setup with 1 << step tiles to a block on each axis. */
static void frame(unsigned width, unsigned height, unsigned step_x, unsigned step_y)
{
    unsigned columns = (width + 15) / 16, rows = (height + 15) / 16;
    unsigned stride = ((columns - 1) >> step_x) + 1, blocks = stride * (((rows - 1) >> step_y) + 1);
    list();
    uint32_t *setup = ram + PLBU / 4;
    setup[2] = step_y << 16 | step_x;
    setup[4] = (columns - 1) << 24 | (rows - 1) << 8;
    setup[6] = stride;
    setup[8] = MANY;
    setup[9] = 0x28000000 | (blocks - 1) | 1;
    setup[12] = bits(width);
    setup[16] = bits(height);
}

static bool clear_only(void)
{
    const uint32_t gp[] = {VS, VS, PLBU, PLBU + 80, LIST, LIST + 512};
    command(0, 0x50000000);
    return prepare_tiles(&mem, &pass, ROOT, gp);
}

/* Store the whole pass and check that each word was written once. */
static void store(bool tiled)
{
    const uint32_t pp[204] = {
        [0] = STREAM, [4] = 0x123456, 0x5a, CLEAR, CLEAR, CLEAR, CLEAR, SIDE - 1, SIDE - 1,
        [20] = STEP_Y << 16 | STEP_X,
        [64] = 2, COLOR, 3, 0, tiled ? 2 : 0, tiled ? SIDE / 16 : SIDE / 2,
        [128] = 1, DEPTH, 15, 0, 2, SIDE / 16
    };
    assert(clear_tiles(&mem, &pass, ROOT, pp) && !pass.remaining && written == 2 * PIXELS);
    for (unsigned i = 0; i < PIXELS; ++i) {
        unsigned x = i % SIDE, y = i / SIDE;
        unsigned at = (y / 16 * (SIDE / 16) + x / 16) * 256 + sx7_texel(x, y);
        assert(target[tiled ? at : i] == (pass.pixels ? pass.pixels[i] : (uint32_t)CLEAR));
        assert(target[PIXELS + i] == (pass.depth_pixels ? pass.depth_pixels[i] : (uint32_t)CLEAR_DEPTH));
    }
}

/* The grid counts tiles in eight bits. The first cases use the block
 * sizes that the stock driver picks for them. */
static void grids(void)
{
    static const struct {
        unsigned width, height;
        uint8_t step_x, step_y;
        bool fits;
    } cases[] = {
        {4096, 4096, STEP_X, STEP_Y, true}, {2049, 1153, 3, 2, true}, {4096, 16, 1, 0, true},
        {16, 4096, 0, 0, true}, {4095, 4081, 4, 4, true}, {4097, 16, 4, 0, false},
        {16, 4097, 0, 4, false}, {8192, 16, 4, 0, false}, {16, 8192, 0, 4, false},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        start();
        frame(cases[i].width, cases[i].height, cases[i].step_x, cases[i].step_y);
        assert(clear_only() == cases[i].fits);
        assert(!cases[i].fits || (pass.width == cases[i].width && pass.height == cases[i].height));
    }
}

static void clears(void)
{
    for (unsigned tiled = 0; tiled < 2; ++tiled) {
        start();
        frame(SIDE, SIDE, STEP_X, STEP_Y);
        assert(clear_only());
        store(tiled);
    }
}

/* A rectangle, a triangle and a triangle in perspective reach the last
 * pixel. Each has a renderer of its own. The triangles also store depth. */
static void corners(void)
{
    static const float at[4][2] = {{4096, 4000.25f}, {4096, 4096}, {4000.25f, 4096}, {4000.25f, 4000.25f}};
    for (unsigned shape = 0; shape < 3; ++shape) {
        start();
        shade(true);
        ram[STATE / 4 + 3] = shape ? 0x3f : 0x3e;
        for (unsigned i = 0; i < 4; ++i) {
            vertex(0, i, at[i][0], at[i][1], 1, shape == 2 ? 0.5f : 1);
        }
        frame(SIDE, SIDE, STEP_X, STEP_Y);
        memset(pass.touched, 1, TILES);                 /* an older pass */
        assert(draw_arrays(shape ? 4 : 6, shape ? 3 : 4, 1, 0));
        assert(raster.counts.rectangles == !shape && raster.counts.general_programs == (shape == 2));
        assert(raster.general.budget == SX7_GENERAL_LIMIT || shape == 2);
        unsigned tiles = 0;
        for (unsigned i = 0; i < TILES; ++i) {
            tiles += pass.touched[i];
        }
        assert(tiles == 36 && pass.touched[TILES - 1]);
        for (unsigned i = 0; i < PIXELS; ++i) {
            unsigned x = i % SIDE, y = i / SIDE;
            bool lit = x >= 4000 && y >= 4000 && (!shape || x + y >= 8096);
            unsigned tile = y / 16 * (SIDE / 16) + x / 16;
            assert(pass.pixels[i] == (lit ? 0xffff8000 : (uint32_t)CLEAR));
            assert(!shape || pass.depth_pixels[tile * 256 + sx7_texel(x, y)] ==
                                 (lit ? 0x5affffff : (uint32_t)CLEAR_DEPTH));
        }
        store(shape);
    }
}

/* One pass may draw 32 full layers of the largest target and no more. A
 * smaller one has room for a page of many layers. */
static void layers(void)
{
    static const struct {
        unsigned width, height, count;
        bool drawn;
    } cases[] = {{SIDE, SIDE, 32, true}, {SIDE, SIDE, 33, false}, {1280, 720, 100, true}};
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        unsigned width = cases[i].width, height = cases[i].height;
        for (unsigned n = 0; n < cases[i].count; ++n) {
            SX7Draw *draw = &raster.draws[n];
            *draw = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .clip = {0, 0, width, height},
                              .fragment = SX7_FS_SOLID, .uniform = {1, 0.5f, 0, 1}};
            for (unsigned k = 0; k < 4; ++k) {
                float x = k == 1 || k == 2, y = k >= 2;
                draw->vertices[k].position = (SX7Vec){{x * width, y * height, 0.5f, 1}};
            }
        }
        pass = (SX7Pass){.width = width, .height = height, .remaining = 1, .directory = ROOT};
        raster.count = cases[i].count;
        assert(sx7_render(&mem, &pass, &raster, (const uint32_t[7]){[6] = CLEAR}) == cases[i].drawn);
        assert(!pass.pixels == !cases[i].drawn);
        assert(!pass.pixels || (raster.counts.rectangles == cases[i].count && pass.pixels[0] == 0xffff8000 &&
                                pass.pixels[width * height - 1] == 0xffff8000));
    }
}

/* The descriptor has room for eleven addresses. The two smallest images
 * lie behind the last one. Here they begin a new page. */
static void textures(void)
{
    static const uint8_t levels[] = {0, 1, 9, 10, 11, 12};
    for (unsigned i = 0; i < SHADES * 1024; ++i) {
        shades[i / 1024][i % 1024] = shade_at(4 * i);
    }
    for (unsigned k = 0; k < 4 * sizeof(levels); ++k) {
        unsigned level = levels[k / 4], side = SIDE >> level, pitch = (side + 15) & ~15u;
        bool tiled = k & 1;
        uint32_t address[SX7_LEVELS] = {TEXTURE}, *d = ram + DESCRIPTOR / 4;
        start();
        mem.page = k & 2 ? large_page : NULL;
        for (unsigned i = 0; i < 10; ++i) {
            unsigned width = SIDE >> i > 16 ? SIDE >> i : 16;
            address[i + 1] = address[i] + 4 * width * width;
        }
        address[10] = (address[10] | 4095) + 1 + 3072;
        address[11] = address[10] + 1024;
        address[12] = address[11] + 1024;
        d[0] = SX7_TEX_RGBA8888;
        d[2] = 4096 | 2048;                             /* nearest */
        set(d, 44, 8, 16 * level);                      /* only this level */
        set(d, 52, 8, 16 * level);
        set(d, 86, 13, SIDE);
        set(d, 99, 13, SIDE);
        set(d, 112, 13, 1);
        set(d, 205, 2, tiled ? 3 : 0);
        for (unsigned i = 0; i < SX7_LEVEL_ADDRESSES; ++i) {
            set(d, 222 + 26 * i, 26, address[i] >> 6);
        }
        SX7Draw *draw = raster.draws;
        *draw = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .clip = {0, 0, 16, 16},
                          .fragment = SX7_FS_SAMPLE, .uniform = {[4] = 1}};
        assert(sx7_texture(&mem, ROOT, UNITS, &draw->texture));
        for (unsigned i = 0; i < 4; ++i) {
            float x = i == 1 || i == 2, y = i >= 2, last = 127.5f / SIDE;
            draw->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0.5f, 1}};
            draw->vertices[i].varying[0] = (SX7Vec){{x + last, y + last, 0, 0}};
        }
        raster.count = 1;
        pass = (SX7Pass){.width = 16, .height = 16, .remaining = 1, .directory = ROOT};
        assert(sx7_render(&mem, &pass, &raster, (const uint32_t[7]){[6] = CLEAR}));
        for (unsigned i = 0; i < 256; ++i) {
            /* Every 256th texel of the base, up to the last one. */
            unsigned x = (i % 16 * 256 + 255) >> level, y = (i / 16 * 256 + 255) >> level;
            unsigned at = tiled ? (y / 16 * (pitch / 16) + x / 16) * 256 + sx7_texel(x, y) : y * pitch + x;
            assert(pass.pixels[i] == shade_at(address[level] + 4 * at));
        }
        set(d, 52, 8, 193);                             /* no level 13 */
        assert(!sx7_texture(&mem, ROOT, UNITS, &draw->texture));
        set(d, 52, 8, 192);
        assert(sx7_texture(&mem, ROOT, UNITS, &draw->texture));
        set(d, 86, 13, SIDE + 1);
        assert(!sx7_texture(&mem, ROOT, UNITS, &draw->texture));
    }
}

int main(void)
{
    (void)sx7_batch;
    (void)arrays;
    (void)lit;
    (void)at;
    grids();
    clears();
    corners();
    layers();
    textures();
    return 0;
}
