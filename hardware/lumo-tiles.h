/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mali-400 tile grids, address translation and the state of one pass.
 *
 * A geometry job describes a grid of 16x16 tiles and one command list per
 * block of tiles. prepare_tiles() checks that description for a pass that
 * only clears. lumo-commands.h uses the same parser for passes that draw,
 * also when a second geometry job goes on with a frame (sx7_list_resumes).
 * lumo-writeback.h stores the finished tiles. Command words and layout
 * follow Linux Lima and Mesa's lima_gpu.h and lima_job.c. All bus
 * addresses here belong to the isolated SX7 guest. */
#ifndef LUMO_SX7_TILES_H
#define LUMO_SX7_TILES_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define TILE_WIDTH 16u
#define TILE_PIXELS (TILE_WIDTH * TILE_WIDTH)
/* The grid word holds each count minus one in eight bits, which allows
 * passes of up to 4096 by 4096 pixels. */
#define TILE_COLS 256u
#define TILE_ROWS 256u
#define TILE_COUNT (TILE_COLS * TILE_ROWS)
#define TILE_PAGES (TILE_COUNT / 4 + 1)

typedef struct {
    unsigned left, top, right, bottom;
} SX7Scissor;

typedef struct {
    uint32_t directory, width, height, blocking, columns, rows, blocks;
    unsigned step_x, step_y, stride, remaining;
    uint32_t lists[TILE_COUNT];
    uint8_t done[TILE_COUNT], selected[TILE_COUNT];
    uint32_t mapping[TILE_PAGES];
#ifdef LUMO_SX7B_DRAW
    uint32_t depth[TILE_PAGES];
    uint32_t outputs[15];
#endif
#ifdef LUMO_SX7A_488
    /* The drawn image, or NULL for a plain clear. With samples it is their
     * mean, and `samples` holds four images of color and then four of depth
     * at the distance `sample_size`. Depth has no mean. */
    const uint32_t *pixels, *depth_pixels, *samples;
    unsigned sample_size;
    uint8_t sample;                     /* the one that is being drawn */
    uint8_t touched[TILE_COUNT];        /* tiles that a draw can reach */
    bool copy;                          /* a single textured reload */
    SX7Scissor copy_box;
    unsigned written;                   /* bytes in this pixel job */
    uint32_t *target[TILE_PAGES];
#endif
} SX7Pass;

/* Transfers are word-aligned and never cross physical pages. A pixel
 * span may contain a full 16x16 tile. The caller translates little-
 * endian pixels on the bus. */
typedef struct {
    bool (*word)(void *, uint32_t, uint32_t *);
    bool (*store)(void *, uint32_t, uint32_t, unsigned);
    void *opaque;
#ifdef LUMO_SX7A_488
    bool (*span)(void *, uint32_t, const uint32_t *, unsigned);
    /* Optional read-only view of a validated 4 KiB physical RAM page.
     * Only valid during a single synchronous pixel job. */
    const uint8_t *(*page)(void *, uint32_t);
    /* Optional native-endian output page. Only for ordinary RAM with
     * write permission, valid for the current PP command. */
    uint32_t *(*target)(void *, uint32_t);
#endif
} SX7Memory;

static bool sx7_dram_page(uint32_t page)
{
    return page < 0x60000000u || (page >= 0x80000000u && page < 0xc0000000u);
}

static bool virtual_page(SX7Memory *mem, uint32_t directory, uint32_t addr,
                         unsigned permission, uint32_t *page)
{
    uint32_t table, entry;
    if (!directory || (directory & 4095) ||
        !mem->word(mem->opaque, directory + 4 * (addr >> 22), &table) || !(table & 1) ||
        !mem->word(mem->opaque, (table & ~4095u) + 4 * ((addr >> 12) & 1023), &entry) ||
        (entry & permission) != permission) {
        return false;
    }
    *page = entry & ~4095u;
    return sx7_dram_page(*page);
}

static bool virtual_word(SX7Memory *mem, uint32_t directory, uint64_t addr, uint32_t *value)
{
    uint32_t page;
    return addr <= UINT32_MAX && !(addr & 3) && virtual_page(mem, directory, addr, 3, &page) &&
           mem->word(mem->opaque, page + (addr & 4095), value);
}

#ifdef LUMO_SX7A_488
static inline bool gpu_words(SX7Memory *mem, uint32_t root, uint64_t address,
                             uint32_t *out, unsigned n)
{
    if (!address || address > UINT32_MAX || (address & 3) || address + 4ULL * n > (1ULL << 32)) {
        return false;
    }
    while (n) {
        uint32_t page;
        if (!virtual_page(mem, root, address, 3, &page)) {
            return false;
        }
        unsigned offset = address & 4095;
        unsigned length = (4096 - offset) / 4;
        length = length < n ? length : n;
        for (unsigned i = 0; i < length; ++i) {
            if (!mem->word(mem->opaque, page + offset + i * 4, out++)) {
                return false;
            }
        }
        address += length * 4;
        n -= length;
    }
    return true;
}
#endif

#ifdef LUMO_SX7A_488
/* The registers of a primitive list. A command loads one from an address,
 * sets it or saves it to an address. */
#define SX7_LIST_LOAD 0x90000100u
#define SX7_LIST_REGISTER 0x10000100u
#define SX7_LIST_SAVE 0xa0000100u
#define SX7_LIST_REGISTERS 16u

/* A page can read what it has drawn before its frame is done. The stock
 * driver then ends the geometry job by saving the list registers, has the
 * pixel processors draw that part, and goes on in a second job. That job
 * names the same tile lists and loads the bounds of the heap (registers 3
 * and 4) before it sets the viewport. The hardware appends to the lists, so
 * the pixel jobs that follow draw both parts. */
static bool sx7_list_resumes(SX7Memory *mem, uint32_t directory, const uint32_t *gp)
{
    uint32_t op;
    return virtual_word(mem, directory, (uint64_t)gp[2] + 44, &op) && op == SX7_LIST_LOAD + 3;
}
#endif

/* Require a positive integral viewport with no fractional edge. */
static unsigned view_pixels(uint32_t word, unsigned maximum)
{
    unsigned exponent = word >> 23;
    if (exponent < 127 || exponent > 139) {
        return 0;
    }
    unsigned shift = 150 - exponent;
    unsigned value = (word & 0x7fffff) | 0x800000;
    unsigned pixels = value >> shift;
    return (pixels << shift) == value && pixels <= maximum ? pixels : 0;
}

/* Keep the clear-only entry point for the other pinned board builds. */
#ifdef LUMO_SX7A_488
static bool tile_grid(SX7Memory *mem, SX7Pass *pass, uint32_t directory, const uint32_t *gp,
                      bool primitives)
#else
static bool prepare_tiles(SX7Memory *mem, SX7Pass *pass, uint32_t directory, const uint32_t *gp)
#endif
{
    /* Block configuration, tile dimensions, stride, list base, viewport,
     * heap bounds and END. The draw parser checks intervening primitives. */
    static const uint32_t opcodes[] = {
        0x1000010b, 0x1000010c, 0x10000109, 0x30000000, 0x28000000, 0x10000107,
        0x10000108, 0x10000105, 0x10000106, 0x10000103, 0x10000104, 0x50000000
    };
    uint32_t values[12], count = 0;
    uint64_t pos = gp[2];

    pass->remaining = 0;
#ifdef LUMO_SX7A_488
    pass->pixels = pass->depth_pixels = pass->samples = NULL;
    pass->copy = false;
    const bool resumes = primitives && sx7_list_resumes(mem, directory, gp);
#else
    const bool resumes = false;
    const bool primitives = false;
#endif
#ifdef LUMO_SX7B_DRAW
    /* Stock SX7B also submits a list with END immediately after the viewport.
     * The two heap bounds are already set in the geometry processor. */
    const bool brief = primitives || gp[3] == pos + 80;
#else
    const bool brief = false;
#endif
    if (primitives) {
        /* A job that only reloads the screen has no vertex commands. A long
         * list ends in another buffer, which can lie below the first one. */
        if (gp[3] - gp[2] <= 80 || ((gp[0] | gp[1] | gp[2] | gp[3]) & 7)) {
            return false;
        }
    } else if (gp[0] != gp[1] || (pos & 7) || (!brief && gp[3] != pos + 96)) {
        return false;
    }
    for (unsigned i = 0; i < 12; i++, pos += 8) {
        if (brief && i == 9) {
            values[9] = gp[4];
            values[10] = gp[5];
            if (primitives) {
                pos = gp[3] - 8;
            }
            i = 11;
        }
        if (resumes && i == 5) {
            pos += 16;                  /* sx7_primitives loads the two registers */
        }
        uint32_t op;
        if (!virtual_word(mem, directory, pos, &values[i]) || !virtual_word(mem, directory, pos + 4, &op)) {
            return false;
        }
        if (i == 4) {
            count = op & 0xffff;
            op &= ~0xffffu;
        }
        if (op != opcodes[i]) {
            return false;
        }
    }
    pass->width = view_pixels(values[6], TILE_COLS * TILE_WIDTH);
    pass->height = view_pixels(values[8], TILE_ROWS * TILE_WIDTH);
    pass->blocking = values[1];
    pass->step_x = values[1] & 0xffff;
    pass->step_y = (values[1] >> 16) & 0xfff;
    /* A pbuffer copy can consist entirely of reloads. The driver supplies
     * their geometry in memory, with no vertex job and both heap bounds
     * zero. sx7_primitives still validates every reload and its sources. */
    bool no_heap = primitives && gp[0] == gp[1] && !gp[4] && !gp[5];
    if (!pass->width || !pass->height || pass->step_x > 4 || pass->step_y > 4 ||
        values[0] != 512 || values[5] || values[7] || (!no_heap && values[9] >= values[10]) || values[11] ||
        values[9] != gp[4] || values[10] != gp[5] || (values[4] & 3)) {
        return false;
    }
    pass->columns = (pass->width + 15) / TILE_WIDTH;
    pass->rows = (pass->height + 15) / TILE_WIDTH;
    pass->stride = ((pass->columns - 1) >> pass->step_x) + 1;
    pass->blocks = (((pass->rows - 1) >> pass->step_y) + 1) * pass->stride;
    if (values[2] != (((pass->columns - 1) << 24) | ((pass->rows - 1) << 8)) ||
        values[3] != pass->stride || count != ((pass->blocks - 1) | 1)) {
        return false;
    }
    for (unsigned i = 0; i < pass->blocks; i++) {
        uint32_t list;
        if (!virtual_word(mem, directory, (uint64_t)values[4] + 4 * i, &list) || !list || (list & 31)) {
            return false;
        }
        pass->lists[i] = list;
    }
    pass->directory = directory;
    pass->remaining = pass->columns * pass->rows;
    memset(pass->done, 0, pass->remaining);
    return true;
}

#ifdef LUMO_SX7A_488
static bool prepare_tiles(SX7Memory *mem, SX7Pass *pass, uint32_t directory, const uint32_t *gp)
{
    return tile_grid(mem, pass, directory, gp, false);
}

/* Within one Mali 16x16 tile, even bits come from x XOR y and odd
 * bits from y. The texture reader and PP writeback use the same layout. */
static inline unsigned sx7_texel(unsigned x, unsigned y)
{
    static const uint8_t spread[16] = {
        0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85
    };
    return spread[(x ^ y) & 15] | (spread[y & 15] << 1);
}
#endif

static inline uint32_t sx7_swap_rb(uint32_t pixel)
{
    return (pixel & 0xff00ff00) | ((pixel & 255) << 16) | ((pixel >> 16) & 255);
}

static inline uint32_t sx7_clear_color(uint32_t word)
{
#ifdef LUMO_SX7A_488
    /* The M60 driver puts red in bits 7:0 of the PP clear value
     * (Lima's Clear Value 8bpc Color). The raster uses 0xAARRGGBB.
     * Convert before blending, independently of the write-back format. */
    return sx7_swap_rb(word);
#else
    return word;
#endif
}
#endif
