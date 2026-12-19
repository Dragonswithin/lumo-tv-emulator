/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Replay synthetic 1080p color and depth clears on four pixel processors.
 * Every byte belongs to this test. No vendor or filesystem input. */
#include <assert.h>

#define LUMO_SX7B_DRAW 1
#include "../hardware/lumo-tiles.h"

#define DIRECTORY 0x1000u
#define TABLES 0x2000u
#define GEOMETRY 0x9000u
#define LISTS 0xa000u
#define COMMANDS 0x10000u
#define COLOR 0x100200u
#define DEPTH 0xa00000u
#define TILES (120u * 68u)
#define RAM_BYTES 0x1400000u

static uint32_t ram[RAM_BYTES / 4], gp[6], pp[256];
static SX7Pass pass;

static bool read_word(void *opaque, uint32_t address, uint32_t *value)
{
    assert(opaque == ram && !(address & 3));
    if (address >= RAM_BYTES) {
        return false;
    }
    *value = ram[address / 4];
    return true;
}

static bool store(void *opaque, uint32_t address, uint32_t value, unsigned n)
{
    assert(opaque == ram && !(address & 3) && n <= 16 && (address & 4095) + n * 4 <= 4096);
    assert((address >= COLOR && address + n * 4 <= COLOR + 1920 * 1080 * 4) ||
           (address >= DEPTH && address + n * 4 <= DEPTH + TILES * 1024));
    for (unsigned i = 0; i < n; i++) {
        ram[address / 4 + i] = value;
    }
    return true;
}

static SX7Memory mem = {.word = read_word, .store = store, .opaque = ram};

static void fixture(void)
{
    const uint32_t commands[] = {
        512, 0x1000010b, 0x20020002, 0x1000010c, 0x77004300, 0x10000109,
        30, 0x30000000, LISTS, 0x280001fd, 0, 0x10000107, 0x44f00000, 0x10000108,
        0, 0x10000105, 0x44870000, 0x10000106, 0, 0x50000000,
    };
    for (unsigned i = 0; i < RAM_BYTES / (4 * 1024 * 1024); i++) {
        ram[DIRECTORY / 4 + i] = (TABLES + 4096 * i) | 1;
    }
    for (unsigned i = 9; i < RAM_BYTES / 4096; i++) {
        ram[TABLES / 4 + i] = i * 4096 | 7;
    }
    for (unsigned i = 0; i < 510; i++) {
        ram[LISTS / 4 + i] = 0x40000 + i * 32;
    }
    memcpy(&ram[GEOMETRY / 4], commands, sizeof(commands));
    gp[2] = GEOMETRY;
    gp[3] = GEOMETRY + sizeof(commands);
    gp[4] = 0x50000;
    gp[5] = gp[4] + 32768;
    pp[4] = 0xffffff;
    pp[5] = 0x86;
    pp[10] = 1919;
    pp[11] = 1079;
    pp[20] = 0x20020002;
    pp[64] = 2;
    pp[65] = COLOR;
    pp[66] = 3;
    pp[69] = 960;
    pp[70] = 2;
    pp[128] = 1;
    pp[129] = DEPTH;
    pp[130] = 15;
    pp[132] = 2;
    pp[133] = 120;
    memset(ram + COLOR / 4, 0x5a, 1920 * 1080 * 4);
}

static void stream(unsigned core)
{
    uint32_t *cursor = ram + COMMANDS / 4;
    for (unsigned i = core; i < TILES; i += 4) {
        unsigned x = i % 120, y = i / 120, block = y / 4 * 30 + x / 4;
        *cursor++ = 0;
        *cursor++ = 0xb8000000 | (y << 8) | x;
        *cursor++ = 0xe0000002 | (ram[LISTS / 4 + block] >> 3);
        *cursor++ = 0xb0000000;
    }
    *cursor++ = 0;
    *cursor = 0xbc000000;
    pp[0] = COMMANDS;
}

int main(void)
{
    fixture();
    ram[GEOMETRY / 4 + 19] = 0xd0000000;
    assert(!prepare_tiles(&mem, &pass, DIRECTORY, gp));
    ram[GEOMETRY / 4 + 19] = 0x50000000;
    gp[3] += 8;
    assert(!prepare_tiles(&mem, &pass, DIRECTORY, gp));
    gp[3] -= 8;
    assert(prepare_tiles(&mem, &pass, DIRECTORY, gp) && pass.remaining == TILES);
    stream(0);
    uint32_t *last = &ram[TABLES / 4 + (DEPTH + TILES * 1024 - 1) / 4096];
    *last &= ~4u;
    assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
    *last |= 4u;
    pp[129] = COLOR + 0x200;
    assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
    pp[129] = DEPTH;
    pp[133]--;
    assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
    pp[133]++;
    pp[6] = pp[7] = pp[8] = pp[9] = 1;
    assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
    pp[6] = pp[7] = pp[8] = pp[9] = 0;
    assert(pass.remaining == TILES && ram[COLOR / 4] == 0x5a5a5a5a && !ram[DEPTH / 4]);
    for (unsigned core = 0; core < 4; core++) {
        stream(core);
        if (core) {
            pp[5] ^= 1;
            assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
            pp[5] ^= 1;
        }
        assert(clear_tiles(&mem, &pass, DIRECTORY, pp));
        assert(pass.remaining == (3 - core) * (TILES / 4));
        /* Each submission must leave the tiles belonging to later
         * processors untouched, including the half-height last row. */
        for (unsigned i = 0; i < 1920 * 1080; i++) {
            unsigned owner = (i % 1920 / 16) % 4;
            assert(ram[COLOR / 4 + i] == (owner <= core ? 0 : 0x5a5a5a5a));
        }
        for (unsigned i = 0; i < TILES * 256; i++) {
            unsigned owner = (i / 256) % 4;
            assert(ram[DEPTH / 4 + i] == (owner <= core ? 0x86ffffff : 0));
        }
        assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
    }
    /* The M60-D1 submits the same clear on another page without Z/S.
     * Disabling that writeback must leave the previous depth plane intact. */
    fixture();
    memset(pp + 128, 0, 64 * sizeof(*pp));
    assert(prepare_tiles(&mem, &pass, DIRECTORY, gp));
    stream(0);
    pp[6] = pp[7] = pp[8] = pp[9] = 0xff000000u;
    assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
    pp[6] = pp[7] = pp[8] = pp[9] = 0;
#ifdef LUMO_SX7A_488
    for (unsigned core = 0; core < 4; core++) {
        stream(core);
        assert(clear_tiles(&mem, &pass, DIRECTORY, pp));
    }
    assert(!pass.remaining);
    for (unsigned i = 0; i < 1920 * 1080; i++) {
        assert(!ram[COLOR / 4 + i]);
    }
#else
    assert(!clear_tiles(&mem, &pass, DIRECTORY, pp));
    assert(pass.remaining == TILES && ram[COLOR / 4] == 0x5a5a5a5a);
#endif
    for (unsigned i = 0; i < TILES * 256; i++) {
        assert(ram[DEPTH / 4 + i] == 0x86ffffff);
    }
    return 0;
}
