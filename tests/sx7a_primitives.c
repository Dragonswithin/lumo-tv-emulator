/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic Mali-400 draws for the primitive types other than plain
 * triangles: points, lines, polygons in perspective, the screen, depth and
 * stencil reloads that start an incremental frame, the rectangle that clears
 * a scissor box, state left over from a dropped draw, a draw with
 * thousands of triangles, and a depth from a program or a polygon offset. Each test builds a job with sx7a_jobs.h and checks
 * the pixels. sx7a_lists.c covers the command lists themselves. */
#include <stdlib.h>

#include "sx7a_jobs.h"

static void points(void)
{
    begin(1);
    shade(true);
    vertex(0, 0, 4, 4, 0, 1);
    vertex(0, 1, 10.5f, 9.5f, 0, 1);
    vertex(0, 2, 15.5f, 15.5f, 0, 1);
    assert(arrays(SX7_POINTS, 3, 1, 4));
    /* An even size centers on a grid corner. The last one is clipped. */
    assert(lit() == 16 + 16 + 9 && at(2, 2) == 0xffff8000 && at(5, 5) == 0xffff8000);
    assert(at(6, 4) == 0xff000000 && at(1, 4) == 0xff000000 && at(13, 15) == 0xffff8000);
    assert(arrays(SX7_POINTS, 2, 1, 1) && lit() == 2 && at(10, 9) == 0xffff8000);
    gp_regs[4] = gp_regs[5] = 0;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp_regs));
    /* Sizes from the vertex program, indexed and not. */
    begin(2);
    shade(true);
    ram[OUTPUTS / 4 + 1] = 0x2021;
    vertex(0, 0, 2, 0, 0, 0);
    vertex(0, 1, 6, 0, 0, 0);
    vertex(0, 2, 0, 0, 0, 0);
    vertex(1, 0, 2, 2, 0, 1);
    vertex(1, 1, 10, 10, 0, 1);
    vertex(1, 2, 13, 3, 0, 1);
    assert(arrays(SX7_POINTS, 3, 2, 0) && lit() == 4 + 36);
    list();
    command(0x2600, 0x1000010b);
    command(STATE, 0x80000000 | (RESULTS + 1024) >> 4);
    command(RESULTS + 1024, 0x10000100);
    command(RESULTS, 0x10000102);
    command(INDICES, 0x10000101);
    command(1 << 24, 0x200000 | SX7_POINTS << 16);
    ram[INDICES / 4] = 1;
    assert(finish(2, 2, true) && lit() == 36 && at(7, 7) == 0xffff8000 && at(12, 12) == 0xffff8000);
}

/* The coordinate within a point reaches 0 and 1 at its outer edges. The
 * last component is the fragment's w, one here. */
static void sprites(void)
{
    begin(1);
    uint32_t *fs = ram + FRAGMENT / 4;
    set(fs, 0, 5, 3);
    set(fs, 5, 1, 1);
    set(fs, 7, 12, 1);
    set(fs, 32 + 2, 2, 3);
    set(fs, 32 + 10, 4, 15);
    set(fs, 32 + 28, 4, 15);
    ram[STATE / 4 + 9] = FRAGMENT | 3;
    vertex(0, 0, 8, 8, 0, 1);
    assert(arrays(SX7_POINTS, 1, 1, 8) && lit() == 64);
    for (unsigned y = 4; y < 12; ++y) {
        for (unsigned x = 4; x < 12; ++x) {
            assert(at(x, y) == (0xff000000 | sx7_unorm((x - 3.5f) / 8) << 16 | sx7_unorm((y - 3.5f) / 8) << 8));
        }
    }
}

static void lines(void)
{
    begin(1);
    shade(true);
    vertex(0, 0, 2.5f, 3.5f, 0, 1);
    vertex(0, 1, 9.5f, 3.5f, 0, 1);
    vertex(0, 2, 9.5f, 12.5f, 0, 1);
    vertex(0, 3, 2.5f, 12.5f, 0, 1);
    /* A line includes its first pixel but not its last. */
    assert(arrays(SX7_LINES, 4, 1, 1) && lit() == 14);
    assert(at(2, 3) == 0xffff8000 && at(8, 3) == 0xffff8000 && at(9, 3) == 0xff000000);
    /* The strip adds the right side, the loop also the left side. */
    assert(arrays(SX7_LINE_STRIP, 4, 1, 1));
    unsigned strip = lit();
    assert(strip >= 14 + 8 && strip <= 14 + 9 && at(9, 7) == 0xffff8000 && at(2, 7) == 0xff000000);
    assert(arrays(SX7_LINE_LOOP, 4, 1, 1) && lit() > strip + 7 && at(2, 7) == 0xffff8000);
    assert(arrays(SX7_LINES, 2, 1, 3) && lit() == 21 && at(5, 2) == 0xffff8000 && at(5, 4) == 0xffff8000);
    /* A diagonal covers one pixel per column. */
    vertex(0, 0, 1.5f, 1.5f, 0, 1);
    vertex(0, 1, 13.5f, 7.5f, 0, 1);
    assert(arrays(SX7_LINES, 2, 1, 1) && lit() == 12);
    assert(!arrays(SX7_LINES, 1, 1, 1) && raster.stage == SX7_STAGE_TOPOLOGY);
}

/* The render state must name the same kind of primitive as the command. */
static void mismatch(void)
{
    begin(1);
    shade(true);
    vertex(0, 0, 4, 4, 0, 1);
    assert(arrays(SX7_POINTS, 1, 1, 4));
    ram[STATE / 4 + 8] = 0xf807;
    commands -= 2;
    assert(!finish(1, 1, false) && raster.stage == SX7_STAGE_STATE);
    list();
    command(0x10002, 0x60000000);
    command(0x7f800000, 0x1000010d);
    assert(!finish(1, 1, false) && raster.stage == SX7_STAGE_COMMAND);
}

static void perspective(void)
{
    begin(2);
    shade(false);
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        vertex(0, i, x, y, 0, 1);
        vertex(1, i, 16 * x, 16 * y, 0, i == 1 || i == 2 ? 0.25f : 1);
    }
    assert(arrays(SX7_TRIANGLE_FAN, 4, 2, 0) && lit() == 256);
    assert(raster.draws[0].fragment == SX7_FS_GENERAL);
    float s = 8.5f / 16, u = s * 0.25f / (1 - s + s * 0.25f);
    assert(fabsf((at(8, 3) >> 16 & 255) - u * 255) <= 1);
}

/* Fragments outside the state's depth range vanish unless the driver
 * disabled the test for that side. */
static void depth_range(void)
{
    begin(1);
    shade(true);
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        vertex(0, i, 16 * x, 16 * y, x, 1);
    }
    ram[STATE / 4 + 4] = 0xc0004000;
    ram[STATE / 4 + 3] = 0x0e;
    assert(arrays(SX7_TRIANGLE_FAN, 4, 1, 0) && lit() == 8 * 16);
    assert(at(3, 5) == 0xff000000 && at(4, 5) == 0xffff8000 && at(11, 5) == 0xffff8000);
    ram[STATE / 4 + 3] = 0x1e;
    assert(arrays(SX7_TRIANGLE_FAN, 4, 1, 0) && lit() == 12 * 16 && at(0, 5) == 0xffff8000);
    ram[STATE / 4 + 3] = 0x2e;
    assert(arrays(SX7_TRIANGLE_FAN, 4, 1, 0) && lit() == 12 * 16 && at(15, 5) == 0xffff8000);
    ram[STATE / 4 + 3] = 0x3e;
    assert(arrays(SX7_TRIANGLE_FAN, 4, 1, 0) && lit() == 256);
}

enum { PRODUCER = 0x7000, MAP = 0x8000, WINDOW = 0x9000, SAVED = 0xb000, VIEW = 0x10000 };

static bool save_texture(void *opaque, uint32_t address, const uint32_t *data, unsigned count)
{
    assert(opaque == ram && !(address & 3) && address >= SAVED && address + 4 * count <= sizeof(ram));
    memcpy(ram + address / 4, data, 4 * count);
    return true;
}

/* A producer owns two linear window pages. A different page table maps
 * the completed one for reading and a private tiled texture for writing.
 * Reusing the window after a copy must leave the texture intact. */
static void copy_window(uint32_t *descriptor)
{
    SX7Memory gpu = mem;
    gpu.span = save_texture;
    ram[PRODUCER / 4] = MAP | 1;
    uint32_t *cmd = ram + ATTRIBUTES / 4;
    cmd[1] = 0xb8000000;
    cmd[2] = 0xe0000002 | (LIST >> 3);
    cmd[3] = 0xb0000000;
    cmd[5] = 0xbc000000;
    uint32_t pp[256] = {[0] = ATTRIBUTES, [64] = 2, [65] = SAVED, [66] = 3, [68] = 2, [69] = 1};
    set(descriptor, 222, 26, VIEW >> 6);
    for (unsigned frame = 0; frame < 5; ++frame) {
        uint32_t page = WINDOW + (frame % 2) * 4096;
        ram[MAP / 4 + VIEW / 4096] = page | 5;
        ram[TABLE / 4 + VIEW / 4096] = page | 3;
        uint32_t output, other;
        assert(virtual_page(&gpu, PRODUCER, VIEW, 5, &output) && output == page);
        assert(!virtual_page(&gpu, PRODUCER, SAVED, 3, &other));
        uint32_t pattern = 0xff000000 | (frame << 16);
        for (unsigned i = 0; i < TILE_PIXELS; ++i) {
            ram[output / 4 + i] = pattern | i;
        }
        assert(sx7_primitives(&gpu, &pass, &raster, ROOT, gp_regs) && pass.copy);
        assert(sx7_render(&gpu, &pass, &raster, pp));
        pp[65] = VIEW;
        assert(!clear_tiles(&gpu, &pass, ROOT, pp));  /* read only */
        pp[65] = SAVED;
        assert(clear_tiles(&gpu, &pass, ROOT, pp) && pass.written == TILE_PIXELS * 4);
        memset(ram + output / 4, 0x55, TILE_PIXELS * 4);
        SX7Texture saved = raster.draws[0].texture;
        saved.address = SAVED;
        saved.tiled = true;
        uint32_t *mapping = raster.texture_pages, pixel;
        assert(sx7_map_texture(&gpu, &saved, ROOT, mapping) == 1 && mapping[0] == SAVED);
        for (unsigned i = 0; i < TILE_PIXELS; ++i) {
            assert(sx7_fetch(&gpu, &saved, mapping, i % 16, i / 16, &pixel));
            assert(pixel == (pattern | i));
        }
    }
    set(descriptor, 222, 26, IMAGE >> 6);
}

/* The reload draws a previous 16x16 image one to one. Three corners come
 * straight from memory and there is no vertex job. The program that Mesa
 * documents also writes the coordinates to register 1. Register 15 drops
 * them. */
static void reload(unsigned dest)
{
    begin(1);
    uint32_t *fs = ram + FRAGMENT / 4;
    set(fs, 0, 5, 6);
    set(fs, 5, 1, 1);
    set(fs, 7, 12, 1 | 2 | (1 << 5));
    set(fs, 32 + 5, 2, 1);
    set(fs, 32 + 10, 4, 15);
    set(fs, 32 + 24, 4, dest);
    set(fs, 32 + 28, 4, 15);
    set(fs, 66 + 42, 20, 0x39001);
    set(fs, 128, 4, 14);
    set(fs, 132, 8, 0xe4);
    set(fs, 160, 4, 15);
    set(fs, 166, 5, 31);
    uint32_t *state = ram + STATE / 4;
    state[2] = 0xf03b1ad2;
    state[3] = 0x0e;
    state[8] = 0xf007;
    state[9] = FRAGMENT | 6;
    state[10] = 1;                                      /* two floats */
    state[13] = 1 << 14 | 1;
    state[15] = RESULTS + 256;
    uint32_t *t = ram + DESCRIPTOR / 4;
    set(t, 0, 6, SX7_TEX_RGBA8888);
    set(t, 16, 15, 64);
    set(t, 32 + 7, 1, 1);
    set(t, 32 + 10, 2, 1);
    set(t, 64 + 8, 1, 1);
    set(t, 64 + 11, 2, 3);
    set(t, 64 + 13, 3, SX7_EDGE);
    set(t, 64 + 16, 3, SX7_EDGE);
    set(t, 86, 13, 16);
    set(t, 99, 13, 16);
    set(t, 112, 13, 1);
    set(t, 222, 26, IMAGE >> 6);
    for (unsigned i = 0; i < 256; ++i) {
        ram[IMAGE / 4 + i] = 0xff000000 | i * 0x010307;
    }
    const float corners[] = {16, 0, 0, 1, 0, 0, 0, 1, 0, 16, 0, 1}, coords[] = {16, 0, 0, 0, 0, 16};
    memcpy(ram + RESULTS / 4, corners, sizeof(corners));
    memcpy(ram + (RESULTS + 256) / 4, coords, sizeof(coords));
    ram[INDICES / 4] = 0x020100;
    list();
    command(STATE, 0x80000000 | RESULTS >> 4);
    command(512, 0x1000010b);
    command(0, 0x1000010a);
    command(INDICES, 0x10000101);
    command(RESULTS, 0x10000100);
    command(3 << 24, 0x200000 | SX7_RELOAD << 16);
    uint32_t *end = commands;
    assert(finish(0, 0, true) && raster.count == 1 && !raster.general.count);
    for (unsigned i = 0; i < 256; ++i) {
        assert(pass.pixels[i] == (0xff000000 | i * 0x010307));
    }
    /* A copy of a finished pbuffer can submit just this reload with no
     * vertex list and no heap. It still needs a well-formed tile list. */
    gp_regs[4] = gp_regs[5] = 0;
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp_regs) && raster.count == 1);
    assert(pass.copy && !pass.copy_box.left && !pass.copy_box.top &&
           pass.copy_box.right == 16 && pass.copy_box.bottom == 16);
    const uint32_t pp[7] = {[6] = 0xff000000};
    assert(sx7_render(&mem, &pass, &raster, pp));
    for (unsigned i = 0; i < 256; ++i) {
        assert(pass.pixels[i] == (0xff000000 | i * 0x010307));
    }
    copy_window(t);
    ram[LISTS / 4] = 0;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp_regs));
    ram[LISTS / 4] = LIST;
    /* Narrow the destination in both dimensions, without changing
     * source coordinates. Write-back must use the destination box. */
    const float region[] = {13, 3, 0, 1, 2, 3, 0, 1, 2, 14, 0, 1};
    memcpy(ram + RESULTS / 4, region, sizeof(region));
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp_regs) && pass.copy);
    assert(pass.copy_box.left == 2 && pass.copy_box.right == 13 &&
           pass.copy_box.top == 3 && pass.copy_box.bottom == 14);
    memcpy(ram + RESULTS / 4, corners, sizeof(corners));
    gp_regs[4] = gp_regs[5] = LIST;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp_regs));
    gp_regs[5] = 0;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp_regs));
    /* A normal draw cannot use the reload setup, nor the reverse. */
    end[-1] = 0x200000 | SX7_TRIANGLES << 16;
    commands = end;
    assert(!finish(0, 0, true) && raster.stage == SX7_STAGE_COMMAND);
    end[-1] = 0x200000 | SX7_RELOAD << 16;
    ram[PLBU / 4 + 20] = 0x2600;
    commands = end;
    assert(!finish(0, 0, true) && raster.stage == SX7_STAGE_COMMAND);
    ram[PLBU / 4 + 20] = 512;
    state[10] = 3;                                      /* half floats */
    commands = end;
    assert(!finish(0, 0, true) && raster.stage == SX7_STAGE_VERTEX);
    state[10] = 1;

    /* The same draw with another state restores depth, stencil or both
     * from raw words. It leaves the color and the other value alone. */
    static const struct {
        uint32_t test, stencil, keep;
    } forms[] = {{0x1c0f, 0x24f, 0}, {0xc0f, 7, 0xff000000}, {0x140e, 0x24f, 0xffffff}};
    state[2] = 0x003b1ad2;
    state[4] = 0xffff0000;
    set(t, 0, 6, SX7_TEX_Z24S8);
    for (unsigned i = 0; i < 256; ++i) {
        ram[IMAGE / 4 + i] = 0x9e3779b9u * (i + 1);
    }
    for (unsigned form = 0; form < 3; ++form) {
        state[3] = forms[form].test;
        state[5] = state[6] = forms[form].stencil;
        state[7] = forms[form].stencil == 7 ? 0 : 0xffff;
        commands = end;
        assert(finish(0, 0, true) && raster.count == 1 && pass.depth_pixels);
        for (unsigned i = 0; i < 256; ++i) {
            uint32_t keep = forms[form].keep, word = ram[IMAGE / 4 + i];
            assert(pass.depth_pixels[sx7_texel(i % 16, i / 16)] == ((word & ~keep) | (0x5a123456 & keep)));
            assert(pass.pixels[i] == 0xff000000);
        }
    }
    /* A stencil without a depth is not modeled, nor is an unknown bit. */
    static const uint32_t bad[] = {0x40e, 0x100e, 0x180f, 0x200e};
    for (unsigned i = 0; i < 4; ++i) {
        state[3] = bad[i];
        commands = end;
        assert(!finish(0, 0, true) && raster.stage == SX7_STAGE_STATE);
    }
    /* Neither is a color from saved depth, nor depth from a color. */
    state[3] = 0x0e;
    commands = end;
    assert(!finish(0, 0, true) && raster.stage == SX7_STAGE_TEXTURE);
    state[3] = 0x1c0f;
    set(t, 0, 6, SX7_TEX_RGBA8888);
    commands = end;
    assert(!finish(0, 0, true) && raster.stage == SX7_STAGE_TEXTURE);
}

/* Clearing part of the screen draws a rectangle far larger than the
 * screen. It has no texture coordinates, and only the scissor bounds it. */
static void scissored_clear(void)
{
    begin(1);
    uint32_t *fs = ram + FRAGMENT / 4;
    set(fs, 0, 5, 5);
    set(fs, 5, 1, 1);
    set(fs, 7, 12, 1 << 5 | 1 << 10);                   /* vector sum, constant */
    set(fs, 32, 4, 12);                                 /* color = constant.xxxx */
    set(fs, 32 + 32, 4, 15);
    set(fs, 32 + 38, 5, 31);
    set(fs, 32 + 44, 16, 0x3c00);
    uint32_t *state = ram + STATE / 4;
    state[0] = 0x00400020;                              /* blue 0x20, green 0x40 */
    state[1] = 0x00c00080;                              /* red 0x80, alpha 0xc0 */
    state[2] = 0xfc321892;                              /* source times constant */
    state[9] = FRAGMENT | 5;
    state[11] = state[12] = state[13] = 0;
    const float corners[] = {4096, 0, 1, 1, 0, 0, 1, 1, 0, 4096, 1, 1};
    memcpy(ram + RESULTS / 4, corners, sizeof(corners));
    ram[INDICES / 4] = 0x020100;
    list();
    command(3u << 30 | 6 << 15 | 2, 0x70000000 | 10 << 13); /* columns 3 to 10, rows 2 to 6 */
    command(STATE, 0x80000000 | RESULTS >> 4);
    command(512, 0x1000010b);
    command(0, 0x1000010a);
    command(INDICES, 0x10000101);
    command(RESULTS, 0x10000100);
    command(3 << 24, 0x200000 | SX7_RELOAD << 16);
    uint32_t *end = commands;
    assert(finish(0, 0, true) && raster.count == 1);
    for (unsigned i = 0; i < 256; ++i) {
        unsigned x = i % 16, y = i / 16;
        assert(at(x, y) == (x >= 3 && x <= 10 && y >= 2 && y <= 6 ? 0xc0804020 : 0xff000000));
    }
    /* A shader that reads coordinates needs an array with room for them.
     * Dividing them by a w of one selects the other rasterizer, which has
     * to see the same coordinates. */
    memset(fs, 0, 32);
    shade(false);
    const float colors[] = {4096, 0, 0.5f, 1, 0, 0, 0.5f, 1, 0, 4096, 0.5f, 1};
    memcpy(ram + (RESULTS + 256) / 4, colors, sizeof(colors));
    state[15] = RESULTS + 256;
    for (unsigned stride = 0; stride < 2; ++stride) {
        state[13] = stride;                             /* four floats need two */
        commands = end;
        assert(!finish(0, 0, true) && raster.stage == SX7_STAGE_VERTEX);
    }
    state[13] = 2;
    for (unsigned general = 0; general < 2; ++general) {
        set(fs, 32, 2, general ? 3 : 0);
        commands = end;
        assert(finish(0, 0, true) && raster.general.count == general);
        assert(at(3, 2) == 0xc0804010 && at(10, 6) == 0xc0804010 && at(2, 2) == 0xff000000);
    }
}

/* The driver drops a reload that a clear makes pointless but leaves the
 * state of it behind, and then starts an array draw. */
static void abandoned(void)
{
    begin(1);
    shade(true);
    vertex(0, 0, 4, 4, 0, 1);
    list();
    command(STATE + 64, 0x80000000 | (RESULTS + 256) >> 4);
    command(512, 0x1000010b);
    command(0, 0x1000010a);
    command(INDICES, 0x10000101);
    command(RESULTS + 256, 0x10000100);
    command(RESULTS + 256, 0x10000100);
    uint32_t *next = commands;
    command(0x10002, 0x60000000);
    command(0x3200, 0x1000010b);
    command(STATE, 0x80000000 | RESULTS >> 4);
    command(0, 0x1000010a);
    command(bits(4), 0x1000010d);
    command(1 << 24, SX7_POINTS << 16);
    command(0x10001, 0x60000000);
    uint32_t *end = commands;
    assert(finish(1, 1, false) && raster.count == 1 && lit() == 16);
    /* The array draw still needs a setup and a render state of its own kind. */
    memcpy(next + 2, (const uint32_t[]){0, 0x1000010a}, 8);
    commands = end;
    assert(!finish(1, 1, false) && raster.stage == SX7_STAGE_COMMAND);
}

/* One draw can hold thousands of triangles, for example a page of text.
 * Its count then needs more than the top byte of the command word. */
static void long_list(void)
{
    enum { PAIRS = 1001 };
    begin(1);
    shade(true);
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        vertex(0, i, 4 * x, 4 * y, 0, 1);
        vertex(0, 4 + i, 8 + 4 * x, 8 + 4 * y, 0, 1);
    }
    for (unsigned i = 0; i < 3 * PAIRS; ++i) {
        unsigned last = i >= 3 * (PAIRS - 1) ? 0x00040004 : 0;
        ram[MANY / 4 + i] = last + (const uint32_t[]){0x00010000, 0x00000002, 0x00030002}[i % 3];
    }
    list();
    command(0x2600, 0x1000010b);
    command(STATE, 0x80000000 | RESULTS >> 4);
    command(RESULTS, 0x10000100);
    command(MANY, 0x10000101);
    command(6u * PAIRS << 24, 0x200000 | SX7_TRIANGLES << 16 | 6 * PAIRS >> 8);
    ram[STATE / 4 + 8] = 0xf807;
    assert(finish(1, 8, true) && raster.count == PAIRS);
    assert(lit() == 32 && at(3, 3) == 0xffff8000 && at(11, 11) == 0xffff8000 && at(4, 4) == 0xff000000);
}

/* A program's own depth replaces the one of its triangle. A polygon offset
 * adds the slope, here a 32nd per pixel, and two steps of the depth. */
static void moved_depth(void)
{
    begin(2);
    shade(false);
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        vertex(0, i, 0.25f, 0, 0, 1);
        vertex(1, i, 16 * x, 16 * y, x / 2, 1);
    }
    ram[STATE / 4 + 3] = 0x83f;                         /* from register 0 */
    assert(arrays(SX7_TRIANGLE_FAN, 4, 2, 0) && pass.depth_pixels);
    assert((pass.depth_pixels[sx7_texel(9, 4)] & 0xffffff) == 0x400000);
    ram[STATE / 4 + 3] = 4u << 24 | 4 << 16 | 0x3f;
    assert(arrays(SX7_TRIANGLE_FAN, 4, 2, 0));
    int depth = pass.depth_pixels[sx7_texel(9, 4)] & 0xffffff;
    assert(abs(depth - (int)(10.5 / 32 * 0xffffff + 2)) <= 1);
}

int main(void)
{
    /* sx7a_raster.c covers batch pairing and the tile writeback. */
    (void)sx7_batch;
    (void)prepare_tiles;
    (void)clear_tiles;
    points();
    sprites();
    lines();
    mismatch();
    perspective();
    depth_range();
    reload(1);
    reload(15);
    scissored_clear();
    abandoned();
    long_list();
    moved_depth();
    return 0;
}
