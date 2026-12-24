/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A small assembler for synthetic Utgard pixel programs, shared by the tests
 * of the interpreter and of its sampler.
 *
 * begin() clears a paged test RAM. The pipe functions add one field each to
 * the bundle in `now`, in their encoded order, and end() writes it behind the
 * bundles before it. decode() and run() pass the program to
 * hardware/lumo-pixel.h with one quad of `input`, and leave its result in
 * `color` and `kept`. image() and scene() describe textures and a draw of
 * 16 x 16 pixels for prepare() and render(). No vendor shader, firmware or
 * GPU is involved. Each test program includes this file once. */
#ifndef SX7A_BUNDLES_H
#define SX7A_BUNDLES_H

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#include "../hardware/lumo-commands.h"
#include "../hardware/lumo-writeback.h"

enum { ROOT = 4096, TABLE = 8192, CODE = 12288, DATA = 16384, STATE = 20480, IMAGES = 24576 };
enum { X = 1, Y = 2, Z = 4, W = 8, XYZW = 15, SAME = 0xe4 };
enum { C0 = 12, C1 = 13, TEXEL = 14, UNIFORM = 15 };

static uint32_t ram[32768 / 4];
static SX7Raster raster;

static inline bool read_word(void *opaque, uint32_t p, uint32_t *value)
{
    assert(opaque == ram && !(p % 4));
    if (p >= sizeof(ram)) {
        return false;
    }
    *value = ram[p / 4];
    return true;
}

static SX7Memory mem = {read_word, NULL, ram, NULL, NULL, NULL};

/* One bundle. Pipes must be added in their encoded order. */
typedef struct {
    uint32_t words[32];
    unsigned bits, pipes;
} Bundle;

static Bundle now;
static unsigned length, previous;

static inline void set(uint32_t *words, unsigned at, unsigned n, uint32_t value)
{
    for (unsigned i = 0; i < n; ++i, ++at) {
        uint32_t mask = 1u << (at & 31);
        words[at >> 5] = (words[at >> 5] & ~mask) | ((value >> i & 1) ? mask : 0);
    }
}

static inline void begin(void)
{
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    for (unsigned page = 3; page < sizeof(ram) / 4096; ++page) {
        ram[TABLE / 4 + page] = (page * 4096) | 7;
    }
    now = (Bundle){ .bits = 32 };
    length = previous = 0;
}

static inline unsigned pipe(unsigned kind)
{
    static const uint8_t size[] = {34, 62, 41, 43, 30, 44, 31, 30, 41, 73, 64, 64};
    assert(now.pipes < 1u << kind);
    now.pipes |= 1u << kind;
    now.bits += size[kind];
    return now.bits - size[kind];
}

static inline void end(bool stop)
{
    unsigned count = (now.bits + 31) / 32;
    uint32_t *out = ram + CODE / 4 + length;
    now.words[0] = count | (stop ? 32 : 0) | (now.pipes << 7);
    memcpy(out, now.words, count * 4);
    if (length) {
        set(ram + CODE / 4 + previous, 19, 6, count);
    }
    previous = length;
    length += count;
    now = (Bundle){ .bits = 32 };
}

static inline unsigned half(float value)
{
    int exponent;
    float mantissa = frexpf(fabsf(value), &exponent);
    unsigned sign = signbit(value) ? 0x8000 : 0;
    return !value ? sign : isinf(value) ? sign | 0x7c00 :
           sign | ((exponent + 14) << 10) | (unsigned)((mantissa * 2 - 1) * 1024);
}

static inline void constant(unsigned slot, float x, float y, float z, float w)
{
    unsigned at = pipe(PIPE_CONST0 + slot);
    const float value[] = {x, y, z, w};
    for (unsigned k = 0; k < 4; ++k) {
        set(now.words, at + 16 * k, 16, half(value[k]));
    }
}

/* Alignment 0, 1 and 2 load one, two and four components. */
static inline void varying(unsigned type, unsigned perspective, unsigned align, unsigned index,
                    unsigned dest, unsigned mask)
{
    unsigned at = pipe(PIPE_VARYING);
    set(now.words, at, 2, perspective);
    set(now.words, at + 2, 2, type);
    set(now.words, at + 5, 2, align);
    set(now.words, at + 10, 4, 15);
    set(now.words, at + 18, 6, index);
    set(now.words, at + 24, 4, dest);
    set(now.words, at + 28, 4, mask);
}

static inline void coordinate(unsigned type, unsigned perspective, unsigned source, unsigned swizzle,
                       unsigned dest, unsigned mask)
{
    unsigned at = pipe(PIPE_VARYING);
    set(now.words, at, 2, perspective);
    set(now.words, at + 2, 2, type);
    set(now.words, at + 10, 4, source);
    set(now.words, at + 16, 8, swizzle);
    set(now.words, at + 24, 4, dest);
    set(now.words, at + 28, 4, mask);
}

static inline unsigned sampler(unsigned index)
{
    unsigned at = pipe(PIPE_SAMPLER);
    set(now.words, at + 30, 12, index);
    set(now.words, at + 42, 20, 0x39001);
    return at;
}

static inline unsigned load(unsigned source, unsigned align, int index)
{
    unsigned at = pipe(PIPE_UNIFORM);
    set(now.words, at, 2, source);
    set(now.words, at + 10, 2, align);
    set(now.words, at + 25, 16, (uint16_t)index);
    return at;
}

static inline unsigned vector(bool add, unsigned op, unsigned a, unsigned aswz, unsigned b, unsigned bswz,
                       unsigned dest, unsigned mask)
{
    unsigned at = pipe(add ? PIPE_VEC_ADD : PIPE_VEC_MUL);
    set(now.words, at, 4, a);
    set(now.words, at + 4, 8, aswz);
    set(now.words, at + 14, 4, b);
    set(now.words, at + 18, 8, bswz);
    set(now.words, at + 28, 4, dest);
    set(now.words, at + 32, 4, mask);
    set(now.words, at + 38, 5, op);
    return at;
}

/* Scalar registers number their components: 4 * register + component. */
static inline unsigned scalar(bool add, unsigned op, unsigned a, unsigned b, unsigned dest)
{
    unsigned at = pipe(add ? PIPE_ADD : PIPE_MUL);
    set(now.words, at, 6, a);
    set(now.words, at + 8, 6, b);
    set(now.words, at + 16, 6, dest);
    set(now.words, at + 22, 1, 1);
    set(now.words, at + 25, 5, op);
    return at;
}

static inline void special(unsigned op, unsigned source, unsigned dest)
{
    unsigned at = pipe(PIPE_COMBINE);
    set(now.words, at + 2, 4, op);
    set(now.words, at + 16, 6, source);
    set(now.words, at + 24, 6, dest);
}

static inline unsigned store(unsigned source, unsigned align, int index)
{
    unsigned at = pipe(PIPE_TEMP);
    set(now.words, at, 2, 3);
    set(now.words, at + 4, 6, source);
    set(now.words, at + 10, 2, align);
    set(now.words, at + 25, 16, (uint16_t)index);
    return at;
}

/* A copy by the store unit. A vector goes to a whole register. A scalar,
 * numbered like the scalar units' operands, goes to one component. */
static inline void move(bool component, unsigned source, unsigned dest, unsigned index)
{
    unsigned at = pipe(PIPE_TEMP);
    set(now.words, at, 4, component);
    set(now.words, at + 4, 6, 4 * (component ? dest : source));
    set(now.words, at + 10, 2, component ? 0 : 2);
    set(now.words, at + 12, 6, component ? source : 0);
    set(now.words, at + 25, 16, component ? index : dest);
}

/* The distance is in words from the start of this bundle. */
static inline void branch(unsigned condition, unsigned a, unsigned b, int distance)
{
    unsigned at = pipe(PIPE_BRANCH);
    set(now.words, at + 4, 6, b);
    set(now.words, at + 10, 6, a);
    set(now.words, at + 16, 1, condition >> 2 & 1);
    set(now.words, at + 17, 1, condition >> 1 & 1);
    set(now.words, at + 18, 1, condition & 1);
    set(now.words, at + 41, 27, (uint32_t)distance);
}

static inline void discard(void)
{
    unsigned at = pipe(PIPE_BRANCH);
    set(now.words, at, 32, 0x007f0003);
}

/* The stock compiler ends (kind 1) or discards (kind 3) on a condition. */
static inline void leave(unsigned kind, unsigned condition, unsigned a, unsigned b)
{
    branch(condition, a, b, 0);
    set(now.words, now.bits - 73, 4, kind);
    set(now.words, now.bits - 73 + 19, 16, kind == 3 ? 15 : 0);
}

/* It also discards on a component below zero, picked by a mask. */
static inline void leave_negative(unsigned source, unsigned mask)
{
    branch(7, 0, 0, 0);
    set(now.words, now.bits - 73, 4, 8);
    set(now.words, now.bits - 73 + 35, 6, source * 4);
    set(now.words, now.bits - 73 + 68, 5, mask);
}

static SX7PixelProgram program;
static SX7PixelBundle bundles[64];
static SX7PixelInput input;
static SX7PixelMachine machine;
static SX7Lanes color[4];
static unsigned kept;

static inline bool decode(void)
{
    return sx7_pixel_decode(&mem, ROOT, CODE | (ram[CODE / 4] & 31), 0, &program, bundles, 64);
}

static inline bool run(unsigned covered)
{
    unsigned budget = 1u << 20;
    input.covered = covered;
    return sx7_pixel_run(&mem, &program, bundles, &input, &machine, &budget, color, &kept);
}

static inline void expect(unsigned k, float a, float b, float c, float d)
{
    const float want[] = {a, b, c, d};
    for (unsigned i = 0; i < 4; ++i) {
        assert(fabsf(color[k][i] - want[i]) <= 1e-5f * (1 + fabsf(want[i])));
    }
}

static inline void quad(unsigned component, float a, float b, float c, float d)
{
    input.varying[component / 4][component % 4] = (SX7Lanes){a, b, c, d};
}

static inline void finish(void)
{
    vector(false, 31, 1, SAME, 0, 0, 0, XYZW);
    end(true);
}

/* A 2x2 RGBA image per unit, in the layout Mesa Lima gives the GPU. */
static inline void image(unsigned unit, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    unsigned descriptor = STATE + 1024 + 64 * unit, pixels = IMAGES + 64 * unit;
    uint32_t *t = ram + descriptor / 4;
    ram[(STATE + 512) / 4 + unit] = descriptor;
    set(t, 0, 6, SX7_TEX_RGBA8888);
    set(t, 32 + 10, 2, 1);
    set(t, 64 + 8, 1, 1);
    set(t, 16, 15, 8);
    set(t, 64 + 11, 2, 3);                              /* nearest */
    set(t, 64 + 13, 3, SX7_EDGE);
    set(t, 64 + 16, 3, SX7_EDGE);
    set(t, 86, 13, 2);
    set(t, 99, 13, 2);
    set(t, 112, 13, 1);
    set(t, 222, 26, pixels >> 6);
    const uint32_t data[] = {a, b, c, d};
    memcpy(ram + pixels / 4, data, sizeof(data));
}

static inline SX7Draw *scene(void)
{
    uint32_t *state = ram + STATE / 4;
    state[2] = 0xfc3b1ad2;
    state[3] = 0x3e;
    state[5] = state[6] = 7;
    state[8] = 0xf807;
    state[9] = CODE | (ram[CODE / 4] & 31);
    state[11] = STATE + 768;
    state[12] = STATE + 512;
    state[13] = 3 << 14;
    ram[(STATE + 768) / 4] = DATA;
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){ .clip = {0, 0, 16, 16}, .indices = {0, 1, 2, 0, 2, 3}, .supplied = 1 };
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        d->vertices[i].position = (SX7Vec){{16 * x, 16 * y, 0.5f, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x, y, 1 - x, 1}};
    }
    sx7_general_reset(&raster.general);
    raster.count = 1;
    return d;
}

static inline bool prepare(SX7Draw *d)
{
    return sx7_fragment(&mem, ROOT, ram + STATE / 4, &raster.general, d, &raster.stage);
}

static inline bool render(SX7Pass *pass)
{
    const uint32_t pp[7] = {[6] = 0xff000000};
    *pass = (SX7Pass){ .width = 16, .height = 16, .remaining = 1, .directory = ROOT };
    return sx7_render(&mem, pass, &raster, pp);
}
#endif
