/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mali-400 tile grids, clear passes and pixel writeback.
 * Command words and layout follow Linux Lima and Mesa's lima_gpu.h and lima_job.c.
 * Only the SX7A compositor path supplies rasterized pixels for drawing.
 * All bus addresses here belong to the isolated SX7 guest. */
#ifndef LUMO_SX7_TILES_H
#define LUMO_SX7_TILES_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#if defined(LUMO_SX7A_488) && defined(__SSE2__)
#include <emmintrin.h>
#endif

#define TILE_WIDTH 16u
#define TILE_PIXELS (TILE_WIDTH * TILE_WIDTH)
#define TILE_COLS 128u
#define TILE_ROWS 72u
#define TILE_COUNT (TILE_COLS * TILE_ROWS)
#define TILE_PAGES (TILE_COUNT / 4 + 1)

typedef struct {
    uint32_t directory, width, height, blocking, columns, rows, blocks;
    unsigned step_x, step_y, stride, remaining;
    uint32_t lists[TILE_COUNT];
    uint8_t done[TILE_COUNT], selected[TILE_COUNT];
    uint32_t mapping[TILE_PAGES];
#ifdef LUMO_SX7B_DRAW
    uint32_t depth[TILE_PAGES];
#ifdef LUMO_SX7A_488
    uint32_t outputs[9];
#else
    uint32_t outputs[7];
#endif
#endif
#ifdef LUMO_SX7A_488
    const uint32_t *pixels, *depth_pixels;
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

/* Require a positive integral viewport with no fractional edge. */
static unsigned view_pixels(uint32_t word, unsigned maximum)
{
    unsigned exponent = word >> 23;
    if (exponent < 127 || exponent > 138) {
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
    pass->pixels = NULL;
    pass->depth_pixels = NULL;
#else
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
        if (gp[0] == gp[1] || gp[3] <= pos + 80 || ((gp[0] | gp[1] | gp[2] | gp[3]) & 7)) {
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
    if (!pass->width || !pass->height || pass->step_x > 4 || pass->step_y > 4 ||
        values[0] != 512 || values[5] || values[7] || values[9] >= values[10] || values[11] ||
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
    memset(pass->done, 0, sizeof(pass->done));
    pass->remaining = pass->columns * pass->rows;
    return true;
}

#ifdef LUMO_SX7A_488
static bool prepare_tiles(SX7Memory *mem, SX7Pass *pass, uint32_t directory, const uint32_t *gp)
{
    return tile_grid(mem, pass, directory, gp, false);
}
#endif

static bool tile_stream(SX7Memory *mem, const SX7Pass *pass, uint32_t start, uint8_t *selected)
{
    uint64_t pos = start;
    if (start & 7) {
        return false;
    }
    for (unsigned i = 0; i <= pass->remaining; i++, pos += 16) {
        uint32_t zero, marker, list, instruction;
        if (!virtual_word(mem, pass->directory, pos, &zero) || zero ||
            !virtual_word(mem, pass->directory, pos + 4, &marker)) {
            return false;
        }
        if (marker == 0xbc000000) {
            return i > 0;
        }
        unsigned x = marker & 255;
        unsigned y = (marker >> 8) & 255;
        unsigned index = y * pass->columns + x;
        if ((marker >> 16) != 0xb800 || x >= pass->columns || y >= pass->rows ||
            selected[index] || pass->done[index]) {
            return false;
        }
        unsigned block = (y >> pass->step_y) * pass->stride + (x >> pass->step_x);
        if (block >= pass->blocks || !virtual_word(mem, pass->directory, pos + 8, &list) ||
            !virtual_word(mem, pass->directory, pos + 12, &instruction) ||
            list != (0xe0000002 | (pass->lists[block] >> 3)) || instruction != 0xb0000000) {
            return false;
        }
        selected[index] = 1;
    }
    return false;
}

static bool store_pixels(SX7Memory *mem, const uint32_t *mapping, uint32_t offset,
                         uint32_t color, unsigned count)
{
    while (count) {
        unsigned left = (4096 - (offset & 4095)) / 4;
        unsigned n = count < left ? count : left;
        if (!mem->store(mem->opaque, mapping[offset >> 12] + (offset & 4095), color, n)) {
            return false;
        }
        offset += n * 4;
        count -= n;
    }
    return true;
}

#ifdef LUMO_SX7B_DRAW
/* The observed depth output uses 16x16 tiles, with Z24 in the low bits and
 * S8 in the high bits. A uniform clear has the same value in every position
 * within a tile, including padding at the bottom edge. */
static bool map_depth(SX7Memory *mem, SX7Pass *pass, const uint32_t *pp, uint32_t size)
{
    const uint32_t *zs = pp + 128;
    const uint32_t color = pp[65];
    uint32_t depth_size = pass->columns * pass->rows * 1024u;
    if (!zs[0]) {
        return true;
    }
    if (zs[0] != 1 || !zs[1] || (zs[1] & 1023) || zs[2] != 15 || zs[3] || zs[4] != 2 ||
        zs[5] != pass->columns || zs[6] || zs[7] || zs[8] || (pp[4] >> 24) || (pp[5] >> 8) ||
        ((uint64_t)color + size > zs[1] && (uint64_t)zs[1] + depth_size > color)) {
        return false;
    }
    uint32_t offset = zs[1] & 4095;
    if ((uint64_t)zs[1] + depth_size > (1ULL << 32)) {
        return false;
    }
    unsigned pages = (offset + depth_size + 4095) / 4096;
    for (unsigned i = 0; i < pages; i++) {
        uint32_t start = (zs[1] & ~4095u) + i * 4096;
        if (!virtual_page(mem, pass->directory, start, 5, &pass->depth[i])) {
            return false;
        }
    }
    return true;
}
#endif

/* Within one Mali 16x16 tile, even bits come from x XOR y and odd
 * bits from y. The texture reader and PP writeback use the same layout. */
#ifdef LUMO_SX7A_488
static inline unsigned sx7_texel(unsigned x, unsigned y)
{
    static const uint8_t spread[16] = {
        0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85
    };
    return spread[(x ^ y) & 15] | (spread[y & 15] << 1);
}

static inline uint32_t sx7_swap_rb(uint32_t pixel)
{
    return (pixel & 0xff00ff00) | ((pixel & 255) << 16) | ((pixel >> 16) & 255);
}

#ifdef __SSE2__
static inline __m128i sx7_swap_quad(__m128i p)
{
    const __m128i rb = _mm_set1_epi32(0x00ff00ff);
    /* Rotate each pixel by 16 bits and take only its R and B. */
    __m128i rotated = _mm_shufflelo_epi16(_mm_shufflehi_epi16(p, 0xb1), 0xb1);
    return _mm_or_si128(_mm_andnot_si128(rb, p), _mm_and_si128(rb, rotated));
}
#endif

static inline void sx7_swap_line(uint32_t *out, const uint32_t *data, unsigned width)
{
    unsigned i = 0;
#ifdef __SSE2__
    for (; i + 4 <= width; i += 4) {
        __m128i p = _mm_loadu_si128((const __m128i *)(data + i));
        _mm_storeu_si128((__m128i *)(out + i), sx7_swap_quad(p));
    }
#endif
    for (; i < width; ++i) {
        out[i] = sx7_swap_rb(data[i]);
    }
}

/* A row or tile can straddle two unrelated physical pages. Both mappings were
 * checked for write permission before the first pixel was committed. */
static bool sx7_store_span(SX7Memory *mem, const uint32_t *map, uint32_t at,
                           const uint32_t *src, unsigned width)
{
    unsigned left = (4096 - (at & 4095)) / 4;
    uint32_t address = map[at >> 12] + (at & 4095);
    if (width <= left) {
        return mem->span(mem->opaque, address, src, width);
    }
    return mem->span(mem->opaque, address, src, left) &&
           mem->span(mem->opaque, map[(at >> 12) + 1], src + left, width - left);
}

/* Within a 4x4 group the X xor Y pattern reverses pairs on odd rows
 * and exchanges the lower two pairs on rows 2 and 3. The high bits of
 * the tile address are identical for all sixteen pixels. */
static inline void sx7_pack_tile(uint32_t *block, const uint32_t *src, unsigned stride, bool swap)
{
#ifdef __SSE2__
    for (unsigned y = 0; y < TILE_WIDTH; y += 4) {
        for (unsigned x = 0; x < TILE_WIDTH; x += 4) {
            const uint32_t *row = src + y * stride + x;
            __m128i a = _mm_loadu_si128((const __m128i *)row);
            __m128i b = _mm_loadu_si128((const __m128i *)(row + stride));
            __m128i c = _mm_loadu_si128((const __m128i *)(row + 2 * stride));
            __m128i d = _mm_loadu_si128((const __m128i *)(row + 3 * stride));
            if (swap) {
                a = sx7_swap_quad(a);
                b = sx7_swap_quad(b);
                c = sx7_swap_quad(c);
                d = sx7_swap_quad(d);
            }
            b = _mm_shuffle_epi32(b, 0xb1);
            d = _mm_shuffle_epi32(d, 0xb1);
            __m128i *p = (__m128i *)(block + sx7_texel(x, y));
            _mm_storeu_si128(p, _mm_unpacklo_epi64(a, b));
            _mm_storeu_si128(p + 1, _mm_unpackhi_epi64(a, b));
            _mm_storeu_si128(p + 2, _mm_unpackhi_epi64(c, d));
            _mm_storeu_si128(p + 3, _mm_unpacklo_epi64(c, d));
        }
    }
#else
    for (unsigned y = 0; y < TILE_WIDTH; ++y) {
        for (unsigned x = 0; x < TILE_WIDTH; ++x) {
            uint32_t p = src[y * stride + x];
            block[sx7_texel(x, y)] = swap ? sx7_swap_rb(p) : p;
        }
    }
#endif
}

static bool sx7_color_tile(SX7Memory *mem, const SX7Pass *pass, unsigned tile,
                           uint32_t offset, unsigned pitch, bool tiled, bool swap, uint32_t color)
{
    unsigned x = tile % pass->columns * TILE_WIDTH, y = tile / pass->columns * TILE_WIDTH;
    unsigned w = pass->width - x, h = pass->height - y;
    w = w < TILE_WIDTH ? w : TILE_WIDTH;
    h = h < TILE_WIDTH ? h : TILE_WIDTH;
    const uint32_t *src = pass->pixels ? pass->pixels + y * pass->width + x : NULL;
    const uint32_t *map = pass->mapping;
    if (tiled) {
        uint32_t base = offset + 1024 * tile;
        /* Incomplete edge tiles must leave unused texels alone. */
        if (w != TILE_WIDTH || h != TILE_WIDTH) {
            for (unsigned row = 0; row < h; ++row) {
                for (unsigned col = 0; col < w; ++col) {
                    uint32_t p = src ? src[row * pass->width + col] : color;
                    uint32_t at = base + 4 * sx7_texel(col, row);
                    if (!mem->store(mem->opaque, map[at >> 12] + (at & 4095),
                                    src && swap ? sx7_swap_rb(p) : p, 1)) {
                        return false;
                    }
                }
            }
            return true;
        }
        if (src) {
            uint32_t block[TILE_PIXELS];
            sx7_pack_tile(block, src, pass->width, swap);
            return sx7_store_span(mem, map, base, block, TILE_PIXELS);
        }
        for (unsigned k = 0; k < TILE_PIXELS; k += TILE_WIDTH) {
            if (!store_pixels(mem, map, base + 4 * k, color, TILE_WIDTH)) {
                return false;
            }
        }
        return true;
    }
    uint32_t at = offset + pitch * y + 4 * x;
    /* For aligned linear output a complete tile row cannot cross a
     * page. A separate lookup for each row still permits a pitch over
     * 4 KiB and unrelated physical pages in any order. */
    if (pass->target[0] && w == TILE_WIDTH) {
        for (unsigned row = 0; row < h; ++row, at += pitch) {
            uint32_t *out = pass->target[at >> 12] + ((at & 4095) >> 2);
            const uint32_t *data = src + row * pass->width;
            if (swap) {
                sx7_swap_line(out, data, TILE_WIDTH);
            } else {
                memcpy(out, data, TILE_WIDTH * 4);
            }
        }
        return true;
    }
    for (unsigned row = 0; row < h; ++row, at += pitch) {
        if (!src) {
            if (!store_pixels(mem, map, at, color, w)) {
                return false;
            }
        } else {
            const uint32_t *data = src + row * pass->width;
            uint32_t line[TILE_WIDTH];
            if (swap) {
                sx7_swap_line(line, data, w);
                data = line;
            }
            if (!sx7_store_span(mem, map, at, data, w)) {
                return false;
            }
        }
    }
    return true;
}
#endif

static bool clear_tiles(SX7Memory *mem, SX7Pass *pass, uint32_t directory, const uint32_t *pp)
{
    const uint32_t *wb = pp + 64;
#ifdef LUMO_SX7A_488
    /* Conjure clears its second 1080p color buffer without a depth
     * writeback. A zero fill is invariant under channel permutations. */
    bool transparent = !pp[6] && (pp[128] || (pass->width == 1920 && pass->height == 1080));
#else
    bool single = pass->width == 1 && pass->height == 1;
#endif
    if (!pass->remaining || directory != pass->directory || pp[20] != pass->blocking ||
        (pp[10] && pp[10] != pass->width - 1) || (pp[11] && pp[11] != pass->height - 1) ||
        pp[6] != pp[7] || pp[6] != pp[8] || pp[6] != pp[9] || !wb[1] || (wb[1] & 3) ||
        wb[0] != 2 || wb[2] != 3 || wb[3] ||
#ifdef LUMO_SX7A_488
        /* Bit 1 appears on transparent-black clears. Its effect on other colors is unknown. */
        wb[7] || wb[8] || ((wb[6] & ~4u) && !(wb[6] == 2 && transparent)) ||
#elif defined(LUMO_SX7B_DRAW)
        wb[7] || wb[8] || ((wb[6] & ~4u) && !(wb[6] == 2 && !pp[6] && pp[128])) ||
#else
        (wb[6] & ~4u) || pp[128] ||
#endif
        pp[192]) {
        return false;
    }
#ifdef LUMO_SX7A_488
    /* Linear pitch counts eight-byte units. Tiled pitch counts full
     * 16x16 blocks, including the partial right and bottom edges. */
    bool tiled = wb[4] == 2;
    if ((pass->pixels && !mem->span) ||
        (tiled ? wb[5] != pass->columns
               : wb[4] || wb[5] * 8ULL < pass->width * 4ULL || wb[5] > TILE_COLS * 8)) {
        return false;
    }
#else
    if (single ? (wb[4] != 2 || wb[5] != 1) : (wb[4] || wb[5] * 8ULL != pass->width * 4ULL)) {
        return false;
    }
#endif
    uint8_t *selected = pass->selected;
    memset(selected, 0, sizeof(pass->selected));
    if (!tile_stream(mem, pass, pp[0], selected)) {
        return false;
    }
    uint32_t *mapping = pass->mapping;
    uint32_t first = wb[1] & 4095;
#ifdef LUMO_SX7A_488
    uint32_t pitch = wb[5] * 8;
    pass->target[0] = NULL;
    bool direct = pass->pixels && !tiled && mem->target && !((first | pitch) & 63);
    uint32_t size = tiled ? pass->columns * pass->rows * 1024
                          : pitch * (pass->height - 1) + 4 * pass->width;
#else
    uint32_t size = pass->width * pass->height * 4;
#endif
    if ((uint64_t)wb[1] + size > (1ULL << 32)) {
        return false;
    }
    for (unsigned i = 0; i < (first + size + 4095) / 4096; i++) {
        uint32_t start = (wb[1] & ~4095u) + i * 4096;
        if (!virtual_page(mem, directory, start, 5, &mapping[i])) {
            return false;
        }
#ifdef LUMO_SX7A_488
        if (direct) {
            pass->target[i] = mem->target(mem->opaque, mapping[i]);
            if (!pass->target[i]) {
                return false;
            }
        }
#endif
    }
#ifdef LUMO_SX7B_DRAW
    if (!map_depth(mem, pass, pp, size)) {
        return false;
    }
    /* Separate pixel processors must agree on the clear values and destinations. */
    const uint32_t outputs[] = {pp[65], pp[6], pp[70], pp[128], pp[129], pp[4], pp[5],
#ifdef LUMO_SX7A_488
                                wb[4], wb[5],
#endif
    };
    if (pass->remaining == pass->columns * pass->rows) {
        memcpy(pass->outputs, outputs, sizeof(outputs));
    } else if (memcmp(pass->outputs, outputs, sizeof(outputs))) {
        return false;
    }
#endif
    uint32_t color = pp[6];
    if (wb[6] & 4) {
        color = (color & 0xff00ff00) | ((color & 255) << 16) | ((color >> 16) & 255);
    }
    for (unsigned i = 0; i < pass->columns * pass->rows; i++) {
        if (selected[i]) {
#ifdef LUMO_SX7A_488
            if (!sx7_color_tile(mem, pass, i, first, pitch, tiled, wb[6] & 4, color)) {
                return false;
            }
#else
            unsigned x = i % pass->columns * TILE_WIDTH;
            unsigned y = i / pass->columns * TILE_WIDTH;
            unsigned width = pass->width - x;
            width = width < TILE_WIDTH ? width : TILE_WIDTH;
            for (unsigned row = y; row < y + TILE_WIDTH && row < pass->height; row++) {
                uint32_t offset = first + 4 * (row * pass->width + x);
                if (!store_pixels(mem, mapping, offset, color, width)) {
                    return false;
                }
            }
#endif
#ifdef LUMO_SX7B_DRAW
            if (pp[128]) {
                uint32_t clear = pp[4] | (pp[5] << 24);
                uint32_t start = (pp[129] & 4095) + i * 1024u;
                for (unsigned row = 0; row < TILE_WIDTH; row++) {
#ifdef LUMO_SX7A_488
                    if (pass->depth_pixels) {
                        const uint32_t *line = pass->depth_pixels + i * 256 + row * TILE_WIDTH;
                        if (!sx7_store_span(mem, pass->depth, start + 64 * row, line, TILE_WIDTH)) {
                            return false;
                        }
                        continue;
                    }
#endif
                    if (!store_pixels(mem, pass->depth, start + 64 * row, clear, TILE_WIDTH)) {
                        return false;
                    }
                }
            }
#endif
            pass->done[i] = 1;
            pass->remaining--;
        }
    }
    return true;
}

#endif
