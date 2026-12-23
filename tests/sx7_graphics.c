/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the real tile decoder and blitter on synthetic, isolated RAM. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "../hardware/lumo-2d.h"
#include "../hardware/lumo-writeback.h"

#define LEN 0x10000u
#define DIR 0x1000u
#define PT 0x2000u
#define GP 0x3000u
#define LIST 0x4000u
#define PP 0x5000u
#define TARGET 0x6ffcu
#define COLOR 0xff112233u

static uint32_t ram[LEN / 4], gp[6], pp[256];
static SX7Pass pass;

static bool read_word(void *opaque, uint32_t address, uint32_t *value)
{
    assert(opaque == ram);
    if ((address & 3) || address >= LEN) {
        return false;
    }
    *value = ram[address / 4];
    return true;
}

static bool write_words(void *opaque, uint32_t address, uint32_t value, unsigned count)
{
    assert(opaque == ram);
    assert(!(address & 3) && address < LEN && count <= (LEN - address) / 4);
    assert((address & 4095) + count * 4 <= 4096);
    for (unsigned i = 0; i < count; i++) {
        ram[address / 4 + i] = value;
    }
    return true;
}

static SX7Memory mem = {read_word, write_words, ram};

static void fixture(bool single)
{
    uint32_t stream[] = {
        512, 0x1000010b, 0, 0x1000010c, single ? 0 : 0x01000000, 0x10000109,
        single ? 1 : 2, 0x30000000, LIST, 0x28000001, 0, 0x10000107,
        single ? 0x3f800000 : 0x42000000, 0x10000108, 0, 0x10000105,
        single ? 0x3f800000 : 0x41800000, 0x10000106,
        0x8000, 0x10000103, 0x9000, 0x10000104, 0, 0x50000000,
    };
    uint32_t jobs[] = {
        0, 0xb8000000, 0xe0001002, 0xb0000000,
        0, 0xb8000001, 0xe0001006, 0xb0000000,
        0, 0xbc000000,
    };
    memset(ram, 0, sizeof(ram));
    memset(pp, 0, sizeof(pp));
    ram[DIR / 4] = PT | 1;
    for (unsigned i = 3; i < 10; i++) {
        ram[PT / 4 + i] = i * 4096 | 7;
    }
    ram[LIST / 4] = 0x8000;
    ram[LIST / 4 + 1] = 0x8020;
    memcpy(&ram[GP / 4], stream, sizeof(stream));
    memcpy(&ram[PP / 4], jobs, sizeof(jobs));
    if (single) {
        ram[PP / 4 + 5] = 0xbc000000;
    }
    gp[2] = GP;
    gp[3] = GP + sizeof(stream);
    gp[4] = 0x8000;
    gp[5] = 0x9000;
    pp[0] = PP;
    pp[6] = pp[7] = pp[8] = pp[9] = COLOR;
    pp[10] = single ? 0 : 31;
    pp[11] = single ? 0 : 15;
    pp[64] = 2;
    pp[65] = TARGET;
    pp[66] = 3;
    pp[68] = single ? 2 : 0;
    pp[69] = single ? 1 : 16;
}

static void tiles(void)
{
    fixture(true);
    assert(prepare_tiles(&mem, &pass, DIR, gp));
    pp[70] = 4;
    assert(clear_tiles(&mem, &pass, DIR, pp) && !pass.remaining);
    assert(ram[TARGET / 4] == 0xff332211 && !ram[TARGET / 4 + 1]);
    assert(!clear_tiles(&mem, &pass, DIR, pp));

    fixture(false);
    assert(prepare_tiles(&mem, &pass, DIR, gp));
    /* Both pages must be writable before the first pixel is stored. */
    ram[PT / 4 + 7] &= ~4u;
    assert(!clear_tiles(&mem, &pass, DIR, pp) && !ram[TARGET / 4]);
    ram[PT / 4 + 7] = 0xa007; /* second output page is noncontiguous */
    assert(clear_tiles(&mem, &pass, DIR, pp));
    assert(ram[TARGET / 4] == COLOR && !ram[TARGET / 4 + 1]);
    for (unsigned i = 0; i < 511; i++) {
        assert(ram[0xa000 / 4 + i] == COLOR);
    }
    assert(!ram[0xa000 / 4 + 511] && !pass.remaining);

    fixture(false);
    assert(prepare_tiles(&mem, &pass, DIR, gp));
    ram[PP / 4 + 5] = 0xb8000000; /* duplicate tile */
    assert(!clear_tiles(&mem, &pass, DIR, pp) && pass.remaining == 2 && !ram[TARGET / 4]);
    ram[PP / 4 + 5] = 0xbc000000;
    assert(clear_tiles(&mem, &pass, DIR, pp) && pass.remaining == 1);
    assert(!clear_tiles(&mem, &pass, DIR, pp));
    pp[0] += 16;
    ram[PP / 4 + 5] = 0xb8000001;
    assert(clear_tiles(&mem, &pass, DIR, pp) && !pass.remaining);

    fixture(false);
    ram[PT / 4 + 3] &= ~2u;
    assert(!prepare_tiles(&mem, &pass, DIR, gp)); /* not readable */
    fixture(false);
    ram[GP / 4 + 12] = 0x3fc00000; /* 1.5 */
    assert(!prepare_tiles(&mem, &pass, DIR, gp));
    fixture(false);
    ram[GP / 4 + 23] = 0x40000000; /* draw instead of end */
    assert(!prepare_tiles(&mem, &pass, DIR, gp));
    assert(!clear_tiles(&mem, &pass, DIR, pp));
    fixture(false);
    assert(prepare_tiles(&mem, &pass, DIR, gp));
    pp[65] = 0xfffffffc;
    assert(!clear_tiles(&mem, &pass, DIR, pp));
    pp[65] = TARGET;
    pp[69]++;
    assert(!clear_tiles(&mem, &pass, DIR, pp));
    pp[69]--;
    ram[PT / 4 + 7] = 0xf5027007;
    assert(!clear_tiles(&mem, &pass, DIR, pp));
    assert(!ram[TARGET / 4]);
}

static void blitter(void)
{
    uint32_t regs[64] = {0};
    const uint32_t base = SURFACE_BASE >> 4;
    uint8_t *pool = calloc(1, SURFACE_END - SURFACE_BASE);
    assert(pool);
    uint32_t *p = (uint32_t *)pool;
    regs[0x24 / 4] = 0xa0000052;
    regs[0x28 / 4] = 0xcc000000;
    regs[0x2c / 4] = 0x80805000;
    regs[0x38 / 4] = 0x10001;
    regs[0x40 / 4] = 0x10001;
    regs[0x64 / 4] = 0x30003;
    regs[0x68 / 4] = base;
    regs[0x6c / 4] = 4;
    regs[0x70 / 4] = 0x84e4e400;
    regs[0xe4 / 4] = COLOR;
    assert(blit(pool, regs));
    assert(p[5] == COLOR && p[6] == COLOR && p[9] == COLOR && p[10] == COLOR);
    assert(!p[4] && !p[7] && !p[8] && !p[11]);
    regs[0x24 / 4] = 0xa0000051;
    regs[0x2c / 4] = 0x80800000;
    regs[0xa8 / 4] = base;
    regs[0xac / 4] = 4;
    regs[0xb0 / 4] = 0x80e4e400;
    regs[0x3c / 4] = 0x10001;
    assert(!blit(pool, regs)); /* overlapping copy */
    regs[0x68 / 4] = base + 4;
    assert(blit(pool, regs) && p[21] == COLOR && p[26] == COLOR);
    regs[0x24 / 4] = 0xa8000071;
    regs[0x2c / 4] = 0x89890000;
    regs[0x34 / 4] = 0x10001;
    regs[0xd8 / 4] = base + 4;
    regs[0xdc / 4] = 4;
    regs[0xe0 / 4] = 0x80e4e400;
    p[5] = 0x80ff0000;
    p[6] = 0;
    assert(blit(pool, regs) && p[21] == 0xff881119 && p[22] == COLOR);
    regs[0x24 / 4] = 0x88000071;
    regs[0x2c / 4] = 0x8989a000;
    regs[0xb4 / 4] = 0xffaaaaaa;
    assert(blit(pool, regs) && p[21] == 0xffaaaaaa);
    regs[0x24 / 4] = 2;
    assert(!blit(pool, regs) && p[21] == 0xffaaaaaa);
    regs[0x24 / 4] = 0x80000002;
    regs[0x70 / 4] = 0x80000000;
    regs[0x2c / 4] = 0x5000;
    regs[0x64 / 4] = 0x10001;
    assert(!blit(pool, regs) && p[21] == 0xffaaaaaa);
    regs[0x64 / 4] = 0x30003;
    assert(blit(pool, regs) && p[21] == COLOR);
    regs[0x68 / 4] = (SURFACE_END >> 4) - 1;
    assert(!blit(pool, regs));
    regs[0x68 / 4] = base - 1;
    assert(!blit(pool, regs));
    regs[0x68 / 4] = base;
    regs[0x40 / 4] = 0xffffffff;
    assert(!blit(pool, regs));
    free(pool);
}

int main(void)
{
    tiles();
    blitter();
    return 0;
}
