/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Write finished Mali-400 tiles to guest RAM.
 *
 * Every pixel processor gets its own list of 16x16 tiles and the same
 * three write-back units. clear_tiles() checks the list and the units,
 * translates every page they write and then stores the tiles: the pixels
 * that sx7_render() in lumo-multisample.h left in the pass, or the clear values
 * if nothing was drawn. A job that fails a check changes no guest RAM.
 *
 * The stock driver numbers its outputs without gaps, color before depth.
 * The unit registers are source, address, format, averaging, layout, pitch,
 * flags, and two for multiple samples. Their names follow Mesa Lima's
 * lima_job.c. The flags follow the settings the stock driver makes.
 *
 * The driver has two uses for averaging (WB_HALF): a mipmap level, and an
 * EGL surface with 16 samples. That one is drawn twice as wide and high in
 * a pass with four samples, so each pixel is the mean of 16.
 *
 * The last two are a bit for each sample and the distance in bytes between
 * their images. Mesa sets four bits for an image that keeps its samples, and
 * none for a plain one, which then gets their mean. Any other set is
 * refused, and so is a plain depth image from a pass with samples: no source
 * tells which of the four values the hardware takes. */
#ifndef LUMO_WRITEBACK_H
#define LUMO_WRITEBACK_H

#include "lumo-tiles.h"
#if defined(LUMO_SX7A_488) && defined(__SSE2__)
#include <emmintrin.h>
#endif

#define WB_SKIP_UNTOUCHED 1u    /* leave a tile that no fragment reached */
#define WB_BOX 2u               /* clip to the box in frame words 10 and 11 */
#define WB_SWAP 4u              /* exchange red and blue */
#define WB_HALF 0x1100u         /* average 2x2 samples into one pixel */
#define WB_SAMPLES 15u          /* store the image of each sample */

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

/* How many images a unit writes, zero if its sample words make no sense. */
static unsigned unit_images(const uint32_t *unit)
{
#ifdef LUMO_SX7A_488
    if (unit[7] == WB_SAMPLES && unit[8] && !(unit[8] & 63) && !unit[3]) {
        return 4;
    }
#endif
    return !unit[7] && !unit[8];
}

#ifdef LUMO_SX7B_DRAW
/* The observed depth output uses 16x16 tiles, with Z24 in the low bits and
 * S8 in the high bits. A uniform clear has the same value in every position
 * within a tile, including padding at the bottom edge. */
static bool map_depth(SX7Memory *mem, SX7Pass *pass, const uint32_t *pp, const uint32_t *zs)
{
    uint32_t depth_size = pass->columns * pass->rows * 1024u;
    if (!zs[0]) {
        return true;
    }
    if (zs[0] != 1 || !zs[1] || (zs[1] & 1023) || zs[2] != 15 || zs[3] || zs[4] != 2 ||
        zs[5] != pass->columns || zs[6] || (pp[4] >> 24) || (pp[5] >> 8)) {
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

#ifdef LUMO_SX7A_488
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

static bool sx7_color_tile(SX7Memory *mem, SX7Pass *pass, unsigned tile,
                           uint32_t offset, unsigned pitch, bool tiled, unsigned flags, uint32_t color)
{
    bool swap = flags & WB_SWAP;
    unsigned x = tile % pass->columns * TILE_WIDTH, y = tile / pass->columns * TILE_WIDTH;
    unsigned w = pass->width - x, h = pass->height - y;
    w = w < TILE_WIDTH ? w : TILE_WIDTH;
    h = h < TILE_WIDTH ? h : TILE_WIDTH;
    if (pass->copy && (flags & WB_SKIP_UNTOUCHED)) {
        /* A partial copy must leave the rest of each edge tile intact.
         * Clip before taking the source pointer and the destination offset. */
        SX7Scissor c = pass->copy_box;
        unsigned right = x + w < c.right ? x + w : c.right;
        unsigned bottom = y + h < c.bottom ? y + h : c.bottom;
        x = x > c.left ? x : c.left;
        y = y > c.top ? y : c.top;
        if (x >= right || y >= bottom) {
            return true;
        }
        w = right - x;
        h = bottom - y;
    }
    pass->written += w * h * 4;
    const uint32_t *src = pass->pixels ? pass->pixels + y * pass->width + x : NULL;
    const uint32_t *map = pass->mapping;
    if (tiled) {
        uint32_t base = offset + 1024 * tile;
        /* Incomplete edge tiles must leave unused texels alone. */
        if (w != TILE_WIDTH || h != TILE_WIDTH) {
            for (unsigned row = 0; row < h; ++row) {
                for (unsigned col = 0; col < w; ++col) {
                    uint32_t p = src ? src[row * pass->width + col] : color;
                    uint32_t at = base + 4 * sx7_texel(x + col, y + row);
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

#ifdef LUMO_SX7A_488
static inline uint32_t sx7_average(const uint32_t *a, const uint32_t *b)
{
    const uint32_t mask = 0x00ff00ff, half = 0x00020002;
    uint32_t rb = (a[0] & mask) + (a[1] & mask) + (b[0] & mask) + (b[1] & mask) + half;
    uint32_t ag = (a[0] >> 8 & mask) + (a[1] >> 8 & mask) + (b[0] >> 8 & mask) + (b[1] >> 8 & mask) + half;
    return (rb >> 2 & mask) | (ag >> 2 & mask) << 8;
}

/* A tile becomes 8x8 pixels of an image that is half as wide and high. The
 * pitch is in the unit's own words, blocks if tiled and else eight bytes. */
static bool sx7_half_tile(SX7Memory *mem, SX7Pass *pass, unsigned tile,
                          uint32_t offset, unsigned pitch, bool tiled, bool swap, uint32_t color)
{
    unsigned left = tile % pass->columns * 8, top = tile / pass->columns * 8;
    unsigned right = left + 8 < pass->width / 2 ? left + 8 : pass->width / 2;
    unsigned bottom = top + 8 < pass->height / 2 ? top + 8 : pass->height / 2;
    pass->written += (right - left) * (bottom - top) * 4;
    for (unsigned y = top; y < bottom; ++y) {
        for (unsigned x = left; x < right; ++x) {
            uint32_t p = color;
            if (pass->pixels) {
                const uint32_t *src = pass->pixels + 2 * (y * pass->width + x);
                p = sx7_average(src, src + pass->width);
                p = swap ? sx7_swap_rb(p) : p;
            }
            uint32_t at = offset + (tiled ? 4 * ((y / 16 * pitch + x / 16) * 256 + sx7_texel(x, y))
                                          : 8 * pitch * y + 4 * x);
            if (!mem->store(mem->opaque, pass->mapping[at >> 12] + (at & 4095), p, 1)) {
                return false;
            }
        }
    }
    return true;
}
#endif

/* Check the color unit `wb` and translate every page it writes. */
static bool map_color(SX7Memory *mem, SX7Pass *pass, const uint32_t *pp, const uint32_t *wb, uint32_t *size)
{
    if (wb[0] != 2 || !wb[1] || (wb[1] & 3) || wb[2] != 3) {
        return false;
    }
    uint32_t first = wb[1] & 4095, width = pass->width, height = pass->height;
#ifdef LUMO_SX7A_488
    if (wb[3]) {
        if (wb[3] != WB_HALF || ((width | height) & 1)) {
            return false;
        }
        width /= 2;
        height /= 2;
    }
    /* Linear pitch counts eight-byte units. Tiled pitch counts full
     * 16x16 blocks, including the partial right and bottom edges. */
    unsigned known = WB_SKIP_UNTOUCHED | WB_BOX | WB_SWAP;
    unsigned columns = (width + 15) / TILE_WIDTH, rows = (height + 15) / TILE_WIDTH;
    bool tiled = wb[4] == 2;
    if ((pass->pixels && !mem->span) ||
        (tiled ? wb[5] != columns
               : wb[4] || wb[5] * 8ULL < width * 4ULL || wb[5] > TILE_COLS * 8)) {
        return false;
    }
    uint32_t pitch = wb[5] * 8;
    pass->target[0] = NULL;
    bool direct = pass->pixels && !tiled && !wb[3] && mem->target && !((first | pitch) & 63);
    *size = tiled ? columns * rows * 1024 : pitch * (height - 1) + 4 * width;
#else
#ifdef LUMO_SX7B_DRAW
    unsigned known = WB_BOX | WB_SWAP;
#else
    unsigned known = WB_SWAP;
#endif
    bool single = width == 1 && height == 1;
    if (wb[3] || (single ? (wb[4] != 2 || wb[5] != 1) : (wb[4] || wb[5] * 8ULL != width * 4ULL))) {
        return false;
    }
    *size = width * height * 4;
#endif
    /* The driver sets the box for a linear buffer with partial tiles. */
    if ((wb[6] & ~known) || (uint64_t)wb[1] + *size > (1ULL << 32) ||
        ((wb[6] & WB_BOX) && (pp[10] != pass->width - 1 || pp[11] != pass->height - 1))) {
        return false;
    }
    for (unsigned i = 0; i < (first + *size + 4095) / 4096; i++) {
        uint32_t start = (wb[1] & ~4095u) + i * 4096;
        if (!virtual_page(mem, pass->directory, start, 5, &pass->mapping[i])) {
            return false;
        }
#ifdef LUMO_SX7A_488
        if (direct) {
            pass->target[i] = mem->target(mem->opaque, pass->mapping[i]);
            if (!pass->target[i]) {
                return false;
            }
        }
#endif
    }
    return true;
}

/* The two units for one of the images that they write, and the source of
 * its pixels. A unit with fewer images is off for the others. */
static bool map_image(SX7Memory *mem, SX7Pass *pass, const uint32_t *pp, const uint32_t *wb,
                      const uint32_t *zs, unsigned image, uint32_t color[9], uint32_t depth[9], uint32_t *size)
{
    memset(color, 0, 9 * sizeof(*color));
    memset(depth, 0, 9 * sizeof(*depth));
    *size = 0;
    if (wb && image < unit_images(wb)) {
        memcpy(color, wb, 9 * sizeof(*color));
        color[1] += image * wb[8];
        if (color[1] < wb[1] || !map_color(mem, pass, pp, color, size)) {
            return false;
        }
    }
    if (zs[0] && image < unit_images(zs)) {
        memcpy(depth, zs, 9 * sizeof(*depth));
        depth[1] += image * zs[8];
#ifdef LUMO_SX7B_DRAW
        return depth[1] >= zs[1] && map_depth(mem, pass, pp, depth);
#else
        return false;
#endif
    }
    return true;
}

#ifdef LUMO_SX7B_DRAW
/* Whether the images of the two units can touch the same memory. The images
 * of one unit follow each other, so the check covers the space between. */
static bool units_overlap(const SX7Pass *pass, const uint32_t *wb, const uint32_t *zs, uint32_t size)
{
    uint64_t color = wb[1], depth = zs[1];
    uint64_t color_end = color + (uint64_t)wb[8] * (unit_images(wb) - 1) + size;
    uint64_t depth_end = depth + (uint64_t)zs[8] * (unit_images(zs) - 1) + pass->columns * pass->rows * 1024u;
    return color_end > depth && depth_end > color;
}
#endif

/* Store one tile through the units that map_image() prepared. */
static bool store_tile(SX7Memory *mem, SX7Pass *pass, const uint32_t *pp, const uint32_t *wb,
                       const uint32_t *zs, unsigned i)
{
    uint32_t color = sx7_clear_color(pp[6]);
    if (wb[6] & WB_SWAP) {
        color = sx7_swap_rb(color);
    }
#ifdef LUMO_SX7A_488
    if (wb[0] && (!(wb[6] & WB_SKIP_UNTOUCHED) || (pass->pixels && pass->touched[i]))) {
        uint32_t first = wb[1] & 4095;
        bool swap = wb[6] & WB_SWAP;
        if (!(wb[3] ? sx7_half_tile(mem, pass, i, first, wb[5], wb[4] == 2, swap, color)
                    : sx7_color_tile(mem, pass, i, first, wb[5] * 8, wb[4] == 2, wb[6], color))) {
            return false;
        }
    }
#else
    unsigned x = i % pass->columns * TILE_WIDTH;
    unsigned y = i / pass->columns * TILE_WIDTH;
    unsigned width = pass->width - x;
    width = width < TILE_WIDTH ? width : TILE_WIDTH;
    for (unsigned row = y; row < y + TILE_WIDTH && row < pass->height; row++) {
        uint32_t offset = (wb[1] & 4095) + 4 * (row * pass->width + x);
        if (!store_pixels(mem, pass->mapping, offset, color, width)) {
            return false;
        }
    }
#endif
#ifdef LUMO_SX7B_DRAW
    if (zs[0]) {
#ifdef LUMO_SX7A_488
        pass->written += TILE_PIXELS * 4;
#endif
        uint32_t clear = pp[4] | (pp[5] << 24);
        uint32_t start = (zs[1] & 4095) + i * 1024u;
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
#else
    (void)zs;
#endif
    return true;
}

static bool clear_tiles(SX7Memory *mem, SX7Pass *pass, uint32_t directory, const uint32_t *pp)
{
    const uint32_t *wb = pp + 64, *zs = pp + 128;
#ifdef LUMO_SX7A_488
    /* Publish only on success. A 4096-square color and depth job with
     * four samples of each fits in an unsigned byte count. */
    pass->written = 0;
    if (wb[0] == 1 && !zs[0]) {
        zs = wb;                        /* no color buffer */
        wb = NULL;
    }
#endif
    if (!pass->remaining || directory != pass->directory || pp[20] != pass->blocking ||
        (pp[10] && pp[10] != pass->width - 1) || (pp[11] && pp[11] != pass->height - 1) ||
        pp[6] != pp[7] || pp[6] != pp[8] || pp[6] != pp[9] || pp[192] ||
        (wb && !unit_images(wb)) || (zs[0] && !unit_images(zs))) {
        return false;
    }
    uint8_t *selected = pass->selected;
    memset(selected, 0, pass->columns * pass->rows);
    if (!tile_stream(mem, pass, pp[0], selected)) {
        return false;
    }
    /* Translate every image before the first store. The first one stays mapped. */
    uint32_t color[9], depth[9], size;
    unsigned images = wb ? unit_images(wb) : 1;
    images = zs[0] && unit_images(zs) > images ? unit_images(zs) : images;
    for (unsigned k = images; k--; ) {
        if (!map_image(mem, pass, pp, wb, zs, k, color, depth, &size)) {
            return false;
        }
    }
#ifdef LUMO_SX7B_DRAW
    if (wb && zs[0] && units_overlap(pass, wb, zs, size)) {
        return false;
    }
#ifdef LUMO_SX7A_488
    const uint32_t *mean = pass->pixels, *first_depth = pass->depth_pixels;
    if (pass->samples && first_depth && zs[0] && unit_images(zs) == 1) {
        return false;
    }
#endif
    /* Separate pixel processors must agree on the clear values and destinations. */
    static const uint8_t shared[] = {4, 5, 6, 64, 65, 67, 68, 69, 70, 71, 72, 128, 129, 135, 136};
    _Static_assert(sizeof(shared) == sizeof(pass->outputs) / sizeof(*pass->outputs), "one word each");
    for (unsigned i = 0; i < sizeof(shared); ++i) {
        if (pass->remaining == pass->columns * pass->rows) {
            pass->outputs[i] = pp[shared[i]];
        } else if (pass->outputs[i] != pp[shared[i]]) {
            return false;
        }
    }
#endif
    bool stored = true;
    for (unsigned k = 0; stored && k < images; ++k) {
#ifdef LUMO_SX7A_488
        if (pass->samples) {
            pass->pixels = wb && unit_images(wb) == 4 ? pass->samples + k * pass->sample_size : mean;
            pass->depth_pixels = first_depth ? pass->samples + (4 + k) * pass->sample_size : NULL;
        }
#endif
        stored = !k || map_image(mem, pass, pp, wb, zs, k, color, depth, &size);
        for (unsigned i = 0; stored && i < pass->columns * pass->rows; i++) {
            stored = !selected[i] || store_tile(mem, pass, pp, color, depth, i);
        }
    }
#ifdef LUMO_SX7A_488
    pass->pixels = mean;
    pass->depth_pixels = first_depth;
#endif
    if (!stored) {
        return false;
    }
    for (unsigned i = 0; i < pass->columns * pass->rows; i++) {
        if (!selected[i]) {
            continue;
        }
        pass->done[i] = 1;
        pass->remaining--;
    }
    return true;
}

#endif
