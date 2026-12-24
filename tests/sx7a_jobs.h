/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic Mali-400 jobs for the tests of single draws and command lists.
 *
 * begin() clears a small paged test RAM and writes a vertex program that
 * copies its attributes, stream descriptors, a render state and tile lists.
 * vertex(), shade() and list() add vertices, a pixel program and the frame
 * setup. command() appends to the list at "commands", and job() appends the
 * vertex job of one draw. finish() ends the primitive list, writes a
 * matching vertex list and draws the frame into pass.pixels. It leaves the
 * geometry registers in gp_regs. The frame has 16 x 16 pixels unless a
 * test changes the words that list() wrote. The layout follows Mesa Lima's
 * lima_draw.c and lima_job.c. No GPU or firmware is involved. Each test
 * program includes this file once. */
#ifndef SX7A_JOBS_H
#define SX7A_JOBS_H

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#include "../hardware/lumo-commands.h"
#include "../hardware/lumo-writeback.h"

enum {
    ROOT = 4096, TABLE = 8192, VS = 12288, SHADER = VS + 256, PLBU = VS + 512, INPUTS = VS + 1024,
    OUTPUTS = VS + 1088, INDICES = VS + 1152, LISTS = VS + 1280, LIST = VS + 1408, UNIFORMS = VS + 2048,
    STATE = 16384, FRAGMENT = STATE + 128, CONSTANTS = STATE + 512, ROWS = STATE + 576,
    UNITS = STATE + 640, DESCRIPTOR = STATE + 704, IMAGE = STATE + 1024,
    ATTRIBUTES = 20480, RESULTS = 24576, MANY = 32768
};

static uint32_t ram[49152 / 4], gp_regs[6];
static SX7Raster raster;
static SX7Pass pass;

static bool read_word(void *opaque, uint32_t p, uint32_t *value)
{
    assert(opaque == ram && !(p % 4));
    if (p >= sizeof(ram)) {
        return false;
    }
    *value = ram[p / 4];
    return true;
}

static SX7Memory mem = {read_word, NULL, ram, NULL, NULL, NULL};

static void set(uint32_t *words, unsigned at, unsigned n, uint32_t value)
{
    for (unsigned i = 0; i < n; ++i, ++at) {
        uint32_t mask = 1u << (at & 31);
        words[at >> 5] = (words[at >> 5] & ~mask) | ((value >> i & 1) ? mask : 0);
    }
}

static uint32_t bits(float value)
{
    uint32_t raw;
    memcpy(&raw, &value, sizeof(raw));
    return raw;
}

static uint32_t *commands;

static void command(uint32_t value, uint32_t op)
{
    *commands++ = value;
    *commands++ = op;
}

/* Copy attribute n to output n. Position is the last output. */
static void begin(unsigned outputs)
{
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    for (unsigned page = 3; page < sizeof(ram) / 4096; ++page) {
        ram[TABLE / 4 + page] = (page * 4096) | 7;
    }
    for (unsigned n = 0; n < outputs; ++n) {
        uint32_t *v = ram + SHADER / 4 + 4 * n;
        set(v, 58, 4, n);
        set(v, 62, 1, 1);
        set(v, 90, 4, n);
        set(v, 94, 1, 1);
        set(v, 95, 4, n);
        set(v, 99, 1, 1);
        set(v, 106, 5, 21);
        set(v, 111, 5, 21);
        for (unsigned i = 0; i < 4; ++i) {
            unsigned start = i < 2 ? 22 + i * 10 : (i - 2) * 10;
            set(v, start, 5, i);
            set(v, start + 5, 5, 22);
            set(v, 71 + 3 * i, 3, i);
        }
        ram[INPUTS / 4 + 2 * n] = ATTRIBUTES + 1024 * n;
        ram[INPUTS / 4 + 2 * n + 1] = 0x8003;           /* four floats */
        ram[OUTPUTS / 4 + 2 * n] = RESULTS + 1024 * n;
        ram[OUTPUTS / 4 + 2 * n + 1] = n + 1 == outputs ? 0x8020 : 0x8003;
    }
    uint32_t *state = ram + STATE / 4;
    state[2] = 0xfc3b1ad2;
    state[3] = 0x3e;
    state[4] = 0xffff0000;
    state[5] = state[6] = 7;
    state[8] = 0xf007;
    state[11] = ROWS;
    state[12] = UNITS;
    state[13] = 1 << 14;
    ram[ROWS / 4] = CONSTANTS;
    ram[UNITS / 4] = DESCRIPTOR;
    for (unsigned i = 0; i < 16; ++i) {
        ram[LISTS / 4 + i] = LIST + 32 * i;
    }
}

static void vertex(unsigned output, unsigned index, float x, float y, float z, float w)
{
    const float value[] = {x, y, z, w};
    memcpy(ram + (ATTRIBUTES + 1024 * output + 16 * index) / 4, value, sizeof(value));
}

/* One bundle that returns the first varying, optionally a solid color. */
static void shade(bool solid)
{
    uint32_t *fs = ram + FRAGMENT / 4;
    if (solid) {
        set(fs, 0, 5, 4);
        set(fs, 5, 1, 1);
        set(fs, 7, 12, (1 << 2) | (1 << 5));
        set(fs, 42, 2, 2);
        set(fs, 73, 4, 15);
        set(fs, 77, 8, 0xe4);
        set(fs, 105, 4, 15);
        set(fs, 111, 5, 31);
        ram[CONSTANTS / 4] = 0x38003c00;                /* red 1, green 0.5 */
        ram[CONSTANTS / 4 + 1] = 0x3c000000;
        ram[STATE / 4 + 9] = FRAGMENT | 4;
    } else {
        set(fs, 0, 5, 3);
        set(fs, 5, 1, 1);
        set(fs, 7, 12, 1);
        set(fs, 32 + 5, 2, 2);
        set(fs, 32 + 10, 4, 15);
        set(fs, 32 + 28, 4, 15);
        ram[STATE / 4 + 9] = FRAGMENT | 3;
    }
}

static void list(void)
{
    commands = ram + PLBU / 4;
    command(512, 0x1000010b);
    command(0, 0x1000010c);
    command(0, 0x10000109);
    command(1, 0x30000000);
    command(LISTS, 0x28000001);
    command(0, 0x10000107);
    command(bits(16), 0x10000108);
    command(0, 0x10000105);
    command(bits(16), 0x10000106);
}

static uint32_t here(void)
{
    return (uint32_t)((char *)commands - (char *)ram);
}

/* Append the vertex job of one draw. Each range has descriptors of its own
 * behind those of the range before it. */
static void job(unsigned outputs, bool indexed, unsigned ranges, const unsigned *vertices)
{
    if (!indexed) {
        command(0x28000, 0x50000000);
        command(1, 0x50000000);
    }
    command(UNIFORMS, 0x30010000);
    command(SHADER, 0x40000000 | (16 * outputs) << 12);
    command(0, 0x10000040);
    command((outputs - 1) * 0x01000100, 0x10000042);
    command(3, 0x10000041);
    for (unsigned i = 0; i < ranges; ++i) {
        command(INPUTS + 8 * outputs * i, 0x20000000 | outputs << 17);
        command(OUTPUTS + 8 * outputs * i, 0x20000008 | outputs << 17);
        command(vertices[i] << 24 | indexed, 0);
        command(0, 0x60000000);
    }
    command(indexed ? 0x18000 : 0, 0x50000000);
}

static bool finish(unsigned outputs, unsigned vertices, bool indexed)
{
    command(0, 0x50000000);
    uint32_t end = here();
    commands = ram + VS / 4;
    if (outputs) {
        job(outputs, indexed, 1, &vertices);
    }
    const uint32_t words[] = {VS, here(), PLBU, end, LIST, LIST + 512};
    memcpy(gp_regs, words, sizeof(words));
    if (!sx7_primitives(&mem, &pass, &raster, ROOT, gp_regs)) {
        return false;
    }
    const uint32_t pp[7] = {[4] = 0x123456, 0x5a, 0xff000000};
    return sx7_render(&mem, &pass, &raster, pp);
}

/* An array draw takes its size from a command unless a size output exists. */
static bool draw_arrays(unsigned mode, unsigned count, unsigned outputs, float width)
{
    command(0x10002, 0x60000000);
    command(0x2200 | (width > 0 ? 0x1000 : 0), 0x1000010b);
    command(STATE, 0x80000000 | (RESULTS + 1024 * (outputs - 1)) >> 4);
    command(0, 0x1000010a);
    command(bits(0), 0x1000010e);
    command(bits(1), 0x1000010f);
    if (width > 0) {
        command(bits(width), 0x1000010d);
    }
    command(count << 24, mode << 16);
    command(0x10001, 0x60000000);
    ram[STATE / 4 + 8] = (ram[STATE / 4 + 8] & ~0xc00u) | (mode ? mode < 4 ? 1 : 2 : 0) << 10;
    return finish(outputs, count, false);
}

static bool arrays(unsigned mode, unsigned count, unsigned outputs, float width)
{
    list();
    return draw_arrays(mode, count, outputs, width);
}

static unsigned lit(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 256; ++i) {
        n += pass.pixels[i] != 0xff000000;
    }
    return n;
}

static uint32_t at(unsigned x, unsigned y)
{
    return pass.pixels[16 * y + x];
}
#endif
