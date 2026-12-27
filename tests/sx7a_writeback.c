/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks of the Mali-400 write-back units in lumo-writeback.h.
 *
 * Each test sets up a finished pass by hand, with its pixels or depth
 * values, and a list of tiles in a small paged RAM. It then compares every
 * word of the output pages, so a stray write also fails. No GPU, firmware
 * or panel is involved. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#include "../hardware/lumo-writeback.h"

/* The two output pages at 0x4000 are mapped in reverse order. */
enum { ROOT = 4096, TABLE = 8192, TEX = 12288, SIDE = 64 };
static uint32_t ram[24576 / 4], pixels[SIDE * SIDE];
static SX7Pass pass;
static unsigned span_count;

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
    ++span_count;
    return true;
}

static SX7Memory mem = {.word = read_word, .store = write_word, .opaque = ram, .span = write_span};

/* Start a pass of the given size with every tile in one processor's list. */
static void begin(unsigned width, unsigned height, uint32_t fill)
{
    memset(ram, 0, sizeof(ram));
    memset(ram + 0x4000 / 4, fill, 8192);
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 0x5005;
    ram[TABLE / 4 + 5] = 0x4005;
    unsigned columns = (width + 15) / 16, rows = (height + 15) / 16;
    pass = (SX7Pass){.directory = ROOT, .width = width, .height = height, .columns = columns, .rows = rows,
        .stride = columns, .blocks = columns * rows, .remaining = columns * rows, .pixels = pixels};
    uint32_t *cmd = ram + TEX / 4;
    for (unsigned i = 0; i < pass.blocks; ++i) {
        pass.lists[i] = 0x10000 + 32 * i;
        *cmd++ = 0;
        *cmd++ = 0xb8000000 | (i / columns) << 8 | i % columns;
        *cmd++ = 0xe0000002 | pass.lists[i] >> 3;
        *cmd++ = 0xb0000000;
    }
    cmd[1] = 0xbc000000;
}

/* A subimage that straddles all four central tile edges. Check the
 * original content beside the copy, even within a tile it touched. */
static void subimage(void)
{
    enum { W = 32, H = 32 };
    for (unsigned mode = 0; mode < 8; ++mode) {
        bool tiled = mode & 1, swap = mode & 2, preserve = mode & 4;
        begin(W, H, 0x37);
        pass.copy = true;
        pass.copy_box = (SX7Scissor){5, 9, 21, 31};
        memset(pass.touched, 1, pass.blocks);
        uint32_t pp[256] = {[0] = TEX, [64] = 2, [65] = 0x4fc0, [66] = 3,
                           [68] = tiled ? 2 : 0, [69] = tiled ? 2 : 16,
                           [70] = (preserve ? WB_SKIP_UNTOUCHED : 0) | (swap ? WB_SWAP : 0)};
        for (unsigned i = 0; i < W * H; ++i) {
            pixels[i] = 0xff446600 | i;
        }
        assert(clear_tiles(&mem, &pass, ROOT, pp) && !pass.remaining);
        assert(pass.written == 4 * (preserve ? 16 * 22 : W * H));
        for (unsigned y = 0; y < H; ++y) {
            for (unsigned x = 0; x < W; ++x) {
                unsigned i = y * W + x;
                unsigned tile = y / 16 * 2 + x / 16;
                unsigned at = tiled ? tile * 256 + sx7_texel(x, y) : i;
                uint32_t want = swap ? sx7_swap_rb(pixels[i]) : pixels[i];
                if (preserve && (x < 5 || x >= 21 || y < 9 || y >= 31)) {
                    want = 0x37373737;
                }
                assert(ram[((pp[65] + 4 * at) ^ 4096) / 4] == want);
            }
        }
    }
}

static void packed_tiles(void)
{
    /* Each source row can start at a different alignment. Reconstruct
     * texel indices from individual bits, independent of the spread table. */
    uint32_t src[32 * 16 + 4], dst[TILE_PIXELS + 5];
    for (unsigned i = 0; i < sizeof(src) / sizeof(*src); ++i) {
        src[i] = i * 977277u + 0x39020f61;
    }
    for (unsigned stride = 16; stride <= 32; ++stride) {
        for (unsigned off = 1; off <= 4; ++off) {
            for (unsigned swap = 0; swap <= 1; ++swap) {
                memset(dst, 0x74, sizeof(dst));
                sx7_pack_tile(dst + off, src + off, stride, swap);
                assert(dst[off - 1] == 0x74747474 && dst[off + TILE_PIXELS] == 0x74747474);
                for (unsigned y = 0; y < 16; ++y) {
                    for (unsigned x = 0; x < 16; ++x) {
                        unsigned j = 0;
                        for (unsigned bit = 0; bit < 4; ++bit) {
                            j |= (((x ^ y) >> bit) & 1u) << (2 * bit);
                            j |= ((y >> bit) & 1u) << (2 * bit + 1);
                        }
                        uint32_t p = src[off + y * stride + x];
                        assert(dst[off + j] == (swap ? sx7_swap_rb(p) : p));
                    }
                }
            }
        }
    }
}

/* Put the first row across a page boundary, with the physical pages in
 * reverse order. Check all padding and the unused corners of edge tiles. */
static void writeback(bool tiled, bool clear)
{
    enum { W = 19, H = 17, OUT = 0x4ff4, PAD = 0x44444444 };
    uint32_t pp[256] = {[0] = TEX, [6] = 0xff010203, [7] = 0xff010203,
        [8] = 0xff010203, [9] = 0xff010203, [10] = W - 1, [11] = H - 1, [64] = 2,
        [65] = OUT, [66] = 3, [68] = tiled ? 2 : 0, [69] = tiled ? 2 : 12, [70] = 4};
    memset(ram, 0, sizeof(ram));
    memset(ram + 0x4000 / 4, 0x44, 8192);
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 0x5005;
    ram[TABLE / 4 + 5] = 0x4003;
    pass = (SX7Pass){.directory = ROOT, .width = W, .height = H, .columns = 2, .rows = 2,
        .stride = 2, .blocks = 4, .remaining = 4, .pixels = clear ? NULL : pixels};
    for (unsigned i = 0; i < W * H; ++i) {
        pixels[i] = 0x80000000u | i;
    }
    uint32_t expected[2048];
    memset(expected, 0x44, sizeof(expected));
    span_count = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t *cmd = ram + TEX / 4;
        pass.lists[i] = 0x10000 + 32 * i;
        cmd[1] = 0xb8000000 | ((i / 2) << 8) | (i % 2);
        cmd[2] = 0xe0000002 | (pass.lists[i] >> 3);
        cmd[3] = 0xb0000000;
        cmd[5] = 0xbc000000;
        if (!i) {
            assert(!clear_tiles(&mem, &pass, ROOT, pp));
            assert(ram[0x5ff4 / 4] == PAD && !span_count);
            ram[TABLE / 4 + 5] = 0x4005;
            pp[69] = UINT32_MAX;
            assert(!clear_tiles(&mem, &pass, ROOT, pp));
            pp[69] = tiled ? 2 : 9;
            if (!tiled) {
                assert(!clear_tiles(&mem, &pass, ROOT, pp));
                pp[69] = 12;
            }
        } else {
            pp[68] = tiled ? 0 : 2;
            pp[69] = tiled ? 12 : 2;
            assert(!clear_tiles(&mem, &pass, ROOT, pp));
            pp[68] = tiled ? 2 : 0;
            pp[69] = tiled ? 2 : 12;
        }
        assert(clear_tiles(&mem, &pass, ROOT, pp));
        assert(pass.remaining == 3 - i);
        for (unsigned y = 0; y < H; ++y) {
            for (unsigned x = 0; x < W; ++x) {
                if (y / 16 * 2 + x / 16 != i) {
                    continue;
                }
                unsigned k = tiled ? i * 256 + sx7_texel(x, y) : 24 * y + x;
                unsigned p = ((OUT + k * 4) ^ 4096) - 0x4000;
                expected[p / 4] = clear ? 0xff010203 : sx7_swap_rb(pixels[y * W + x]);
            }
        }
        assert(!memcmp(expected, ram + 0x4000 / 4, sizeof(expected)));
    }
    assert(span_count == (clear ? 0 : tiled ? 2 : 35));
}

static unsigned target_missing, target_requests;

static uint32_t *target_page(void *opaque, uint32_t address)
{
    assert(opaque == ram && (address == 0x4000 || address == 0x5000));
    ++target_requests;
    return address == target_missing ? NULL : ram + address / 4;
}

static void linear_pages(void)
{
    enum { W = 35, H = 17, OUT = 0x4fc0, PITCH = 192 };
    uint32_t pp[256] = {[0] = TEX, [10] = W - 1, [11] = H - 1,
        [64] = 2, [65] = OUT, [66] = 3, [69] = PITCH / 8};
    uint32_t expected[2048];
    SX7Memory direct = mem;
    direct.target = target_page;
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 0x5005;
    for (unsigned i = 0; i < W * H; ++i) {
        pixels[i] = i * 381737u + 77;
    }
    /* Flag bit 2 swaps red and blue. Bit 0 keeps the old pixels of a tile
     * that no draw reached, here the middle one of the second row. An
     * unknown bit still fails. */
    for (unsigned variant = 0; variant < 4; ++variant) {
        unsigned swap = variant & 1, keep = variant >> 1;
        pass = (SX7Pass){.directory = ROOT, .width = W, .height = H, .columns = 3, .rows = 2,
            .stride = 3, .blocks = 6, .remaining = 6, .pixels = pixels, .touched = {1, 1, 1, 1, 0, 1}};
        pp[70] = 8;
        assert(!clear_tiles(&direct, &pass, ROOT, pp));
        pp[70] = 4 * swap | keep;
        memset(expected, 0x35, sizeof(expected));
        memcpy(ram + 0x4000 / 4, expected, sizeof(expected));
        for (unsigned core = 0; core < 2; ++core) {
            uint32_t *p = ram + TEX / 4;
            for (unsigned i = core; i < 6; i += 2) {
                pass.lists[i] = 0x10000 + 32 * i;
                *p++ = 0;
                *p++ = 0xb8000000 | ((i / 3) << 8) | (i % 3);
                *p++ = 0xe0000002 | (pass.lists[i] >> 3);
                *p++ = 0xb0000000;
            }
            *p++ = 0;
            *p = 0xbc000000;
            /* Reject a read-only last page or a missing physical
             * mapping before any earlier page can be changed. Repeat
             * for each PP to exclude stale translations. */
            ram[TABLE / 4 + 5] = 0x4003;
            target_requests = 0;
            assert(!clear_tiles(&direct, &pass, ROOT, pp));
            assert(target_requests == 1);
            ram[TABLE / 4 + 5] = 0x4005;
            target_missing = 0x4000;
            assert(!clear_tiles(&direct, &pass, ROOT, pp));
            assert(!memcmp(expected, ram + 0x4000 / 4, sizeof(expected)));
            target_missing = span_count = 0;
            assert(clear_tiles(&direct, &pass, ROOT, pp));
            assert(target_requests == 5 && pass.remaining == (1 - core) * 3);
            for (unsigned y = 0; y < H; ++y) {
                for (unsigned x = 0; x < W; ++x) {
                    unsigned tile = 3 * (y / 16) + x / 16;
                    if (tile % 2 == core && !(keep && tile == 4)) {
                        unsigned physical = (OUT + y * PITCH + 4 * x) ^ 4096;
                        uint32_t v = pixels[y * W + x];
                        expected[(physical - 0x4000) / 4] = swap ? sx7_swap_rb(v) : v;
                    }
                }
            }
            assert(!memcmp(expected, ram + 0x4000 / 4, sizeof(expected)));
            assert(span_count == (core ? 1u : 16u)); /* Only the short right edge. */
        }
    }
}

/* The driver averages 2x2 pixels for a mipmap level, and for the image of a
 * surface with 16 samples. The first is tiled, a window is linear. */
static void half_size(void)
{
    enum { W = 38, H = 34, OUT = 0x4400, PITCH = 80, FILL = 0x31 };
    uint32_t pp[256] = {[0] = TEX, [64] = 2, [65] = OUT, [66] = 3, [67] = 0x1100, [68] = 2, [69] = 2};
    for (unsigned i = 0; i < W * H; ++i) {
        pixels[i] = i * 2654435761u;
    }
    for (unsigned i = 0; i < 4; ++i) {
        bool swap = i & 1, linear = i & 2;
        begin(W, H, FILL);
        pp[68] = linear ? 0 : 2;
        pp[69] = linear ? PITCH / 8 : 2;
        pp[70] = 4 * swap;
        uint32_t expected[2048];
        memset(expected, FILL, sizeof(expected));
        for (unsigned y = 0; y < H / 2; ++y) {
            for (unsigned x = 0; x < W / 2; ++x) {
                uint32_t p = 0;
                for (unsigned lane = 0; lane < 32; lane += 8) {
                    unsigned sum = 2;
                    for (unsigned k = 0; k < 4; ++k) {
                        sum += pixels[(2 * y + k / 2) * W + 2 * x + k % 2] >> lane & 255;
                    }
                    p |= sum / 4 << lane;
                }
                unsigned at = (OUT + (linear ? PITCH * y + 4 * x
                                             : 4 * ((y / 16 * 2 + x / 16) * 256 + sx7_texel(x, y)))) ^ 4096;
                expected[(at - 0x4000) / 4] = swap ? sx7_swap_rb(p) : p;
            }
        }
        /* The pitch belongs to the small image. Other factors and an odd
         * size are not known to occur. */
        const unsigned bad[][3] = {{69, linear ? 9 : 3, pp[69]}, {67, 0x100, 0x1100}, {67, 0x2200, 0x1100},
                                   {68, 1, pp[68]}};
        for (unsigned k = 0; k < sizeof(bad) / sizeof(*bad); ++k) {
            pp[bad[k][0]] = bad[k][1];
            assert(!clear_tiles(&mem, &pass, ROOT, pp));
            pp[bad[k][0]] = bad[k][2];
        }
        pass.width = W - 1;
        assert(!clear_tiles(&mem, &pass, ROOT, pp));
        pass.width = W;
        assert(ram[0x5400 / 4] == FILL * 0x01010101u);
        assert(clear_tiles(&mem, &pass, ROOT, pp) && !pass.remaining);
        assert(pass.written == 4 * (W / 2) * (H / 2));
        assert(!memcmp(expected, ram + 0x4000 / 4, sizeof(expected)));
    }
    /* A level that is only cleared keeps its color. */
    begin(32, 32, FILL);
    pass.pixels = NULL;
    pp[6] = pp[7] = pp[8] = pp[9] = 0x80402010;
    pp[68] = 2;
    pp[69] = 1;
    assert(clear_tiles(&mem, &pass, ROOT, pp) && !pass.remaining);
    for (unsigned i = 0; i < 2048; ++i) {
        assert(ram[0x4000 / 4 + i] == (i >= 0x1400 / 4 && i < 0x1800 / 4 ? 0x80402010 : FILL * 0x01010101u));
    }
}

/* A target without a color buffer uses the first unit for depth. */
static void depth_only(void)
{
    enum { OUT = 0x4c00 };
    static uint32_t depth[2 * TILE_PIXELS];
    uint32_t pp[256] = {[0] = TEX, [4] = 0xfedcba, [5] = 0x98, [64] = 1, [65] = OUT, [66] = 15, [68] = 2, [69] = 2};
    for (unsigned i = 0; i < 2 * TILE_PIXELS; ++i) {
        depth[i] = i * 40503u;
    }
    for (unsigned drawn = 0; drawn < 2; ++drawn) {
        begin(32, 16, 0);
        pass.depth_pixels = drawn ? depth : NULL;
        pp[128] = 1;                                    /* two depth units */
        assert(!clear_tiles(&mem, &pass, ROOT, pp));
        pp[128] = 0;
        ram[TABLE / 4 + 5] = 0x4003;                    /* read-only second page */
        assert(!clear_tiles(&mem, &pass, ROOT, pp) && !ram[0x5c00 / 4]);
        ram[TABLE / 4 + 5] = 0x4005;
        assert(clear_tiles(&mem, &pass, ROOT, pp) && !pass.remaining);
        assert(pass.written == 2 * TILE_PIXELS * 4);
        for (unsigned i = 0; i < 2048; ++i) {
            unsigned at = (i * 4 ^ 4096) - 0xc00;
            uint32_t want = at / 4 >= 2 * TILE_PIXELS ? 0 : drawn ? depth[at / 4] : 0x98fedcba;
            assert(ram[0x4000 / 4 + i] == want);
        }
    }
}

/* The box in frame words 10 and 11 keeps the last tiles of a linear
 * buffer within its size. It has to describe the whole target. */
static void box(void)
{
    enum { W = 24, H = 9, OUT = 0x4000 };
    uint32_t pp[256] = {[0] = TEX, [10] = W - 1, [11] = H - 1, [64] = 2, [65] = OUT, [66] = 3, [69] = W / 2, [70] = 2};
    pp[6] = pp[7] = pp[8] = pp[9] = 0xff282838;
    begin(W, H, 0x55);
    pass.pixels = NULL;
    for (unsigned word = 10; word <= 11; ++word) {
        uint32_t last = pp[word];
        pp[word] = 0;
        assert(!clear_tiles(&mem, &pass, ROOT, pp));
        pp[word] = last;
    }
    /* Separate buffers per sample are not modeled. */
    for (unsigned word = 71; word <= 72; ++word) {
        pp[word] = 15;
        assert(!clear_tiles(&mem, &pass, ROOT, pp));
        pp[word] = 0;
    }
    assert(clear_tiles(&mem, &pass, ROOT, pp) && !pass.remaining);
    for (unsigned i = 0; i < 2048; ++i) {
        assert(ram[0x4000 / 4 + i] == (i >= 1024 && i - 1024 < W * H ? 0xff382828 : 0x55555555));
    }
    /* Without a draw, a pass that skips untouched tiles writes nothing. */
    begin(W, H, 0x55);
    pass.pixels = NULL;
    pp[70] = 3;
    assert(clear_tiles(&mem, &pass, ROOT, pp) && !pass.remaining && ram[0x5000 / 4] == 0x55555555);
    assert(!pass.written);
}

int main(void)
{
    (void)prepare_tiles;                /* covered by sx7b_tiles.c */
    packed_tiles();
    subimage();
    writeback(false, false);
    writeback(true, false);
    writeback(false, true);
    writeback(true, true);
    linear_pages();
    half_size();
    depth_only();
    box();
    return 0;
}
