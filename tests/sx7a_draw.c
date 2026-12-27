/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic menu, mask and display surfaces. No stock artwork required. */
#include <assert.h>
#include <stdlib.h>

#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#include "../hardware/lumo-2d.h"

#define PAGE (SX7B_PAGE_BYTES / 16u)
#define FIRST (SURFACE_BASE / 16u)
#define WORK (FIRST + 2u * PAGE)
#define IMAGE (WORK + PAGE)
#define ATLAS (IMAGE + PAGE)
#define FRAMES (SX7A_FRAMES_BASE / 16u)
#define XY(x, y) (((uint32_t)(x) << 16) | (y))

/* Compare the row walker with a byte map, including a narrow mask on
 * one side and a four-byte pixel on the other. Every span fits 32 bytes. */
static void row_intersections(void)
{
    uint8_t bytes[32] = {0};
    struct span { unsigned pitch, width, height, start; uint32_t map; };
    struct span spans[15 * 4 * 13];
    unsigned count = 0;
    for (unsigned pitch = 1; pitch <= 5; ++pitch) {
        for (unsigned width = 1; width <= pitch; ++width) {
            uint32_t mask = 0;
            for (unsigned height = 1; height <= 4; ++height) {
                mask |= ((1u << width) - 1) << ((height - 1) * pitch);
                for (unsigned start = 0; start <= 12; ++start) {
                    spans[count++] = (struct span){pitch, width, height, start, mask << start};
                }
            }
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned j = 0; j < count; ++j) {
            const struct span *a = &spans[i], *b = &spans[j];
            assert(blit_overlap(bytes + a->start, a->pitch, a->width, a->height,
                                bytes + b->start, b->pitch, b->width, b->height)
                   == !!(a->map & b->map));
        }
    }
}

static void over_rows(void)
{
    /* Every alpha and destination byte, with incomplete groups, unaligned
     * starts, saturation and RGB remaining under transparent pixels. */
    uint32_t src[268], dst[268], expected[268];
    for (unsigned sa = 0; sa < 256; ++sa) {
        for (unsigned x = 0; x < 268; ++x) {
            src[x] = (sa << 24) | ((x * 0x39e855) & 0xffffff);
            dst[x] = expected[x] = (x & 255) * 0x01010101;
        }
        for (unsigned i = 0; i < 4; ++i) {
            src[40 + i] = i * 0x55123456;
        }
        unsigned width = 259 + sa % 4;
        for (unsigned i = 0; i < width; ++i) {
            expected[3 + i] = over(src[i + 1], expected[i + 3], true);
        }
        sx7a_over_row(dst + 3, src + 1, width);
        assert(!memcmp(dst, expected, sizeof(dst)));
    }
}

static void straight_rows(void)
{
    /* Exercise every pair of alphas at every plane opacity. Include
     * uniform clear/opaque groups and a mixed group with a zero divisor.
     * Unaligned starts and sentinel pixels check the tails. */
    uint32_t src[272], dst[272], expected[272];
    for (unsigned sa = 0; sa < 256; ++sa) {
        for (unsigned i = 0; i < 272; ++i) {
            src[i] = (sa << 24) | ((i * 0x1d5b69u) & 0xffffff);
        }
        src[265] = 0x00fffe42;
        for (unsigned opacity = 0; opacity < 256; ++opacity) {
            unsigned width = 265 + opacity % 4;
            for (unsigned i = 0; i < 272; ++i) {
                unsigned a = i < 256 ? i : (i < 260 || i == 264) ? 0 : 255;
                dst[i] = expected[i] = (a << 24) | ((i * 0x31599au + sa) & 0xffffff);
            }
            for (unsigned x = 0; x < width; ++x) {
                uint32_t pixel = src[x + 1];
                unsigned alpha = ((pixel >> 24) * opacity + 127) / 255;
                expected[x] = straight_over((pixel & 0xffffff) | (alpha << 24), expected[x]);
            }
            sx7a_straight_row(dst, src + 1, width, opacity);
            assert(!memcmp(dst, expected, sizeof(dst)));
        }
    }
}

static void filter_rows(void)
{
    const unsigned steps[] = {1, 0x197a, 0x3d01, 0x7fff, 0x8000, 0xffff, 0x10000, 0x18005, 0xffffff};
    const unsigned phases[] = {0, 1, 0x3a10, 0x7fff, 0x8000, 0xfffe, 0xffff};
    uint32_t top[192], bottom[192], out[258];
    for (unsigned x = 0; x < 192; ++x) {
        top[x] = x & 1 ? 0xff00ff00 : x * 0x1459ea5u;
        bottom[x] = ~top[x];
    }
    /* Include a run ending just before a column boundary, both clamps,
     * a single-column window and positions beyond the 32-bit range. */
    for (unsigned k = 0; k < sizeof(steps) / sizeof(*steps); ++k) {
        unsigned dx = steps[k];
        for (unsigned t = 0; t < sizeof(phases) / sizeof(*phases); ++t) {
            unsigned fy = phases[t], left = t == 1 ? 191 : t;
            uint64_t starts[] = {0, (left << 16) + fy, (191u << 16) - 1, UINT64_C(1) << 33};
            for (unsigned p = 0; p < 4; ++p) {
                unsigned w = 256 - p;
                out[0] = out[w + 1] = 0x73a8d417;
                sx7a_filter_row(out + 1, top, bottom, w, left, 191, starts[p], dx, fy);
                assert(out[0] == 0x73a8d417 && out[w + 1] == 0x73a8d417);
                for (unsigned j = 0; j < w; ++j) {
                    unsigned x = sx7a_clamp_axis(starts[p] + (uint64_t)j * dx, left, 191);
                    unsigned i = x >> 16;
                    assert(out[j + 1] == sx7a_filter(top + i, bottom + i, i < 191, x & 65535u, fy));
                }
            }
        }
    }
}

static void scale_test(uint8_t *pool, uint32_t *work, uint32_t *image)
{
    /* Synthetic ramp with texels in the corners and poison in the padding. */
    uint32_t r[64] = {
        [0x24/4] = 0xac100071, [0x28/4] = 0xcc000000, [0x2c/4] = 0x89890700,
        [0x34/4] = XY(5, 3), [0x38/4] = XY(5, 3), [0x40/4] = XY(3, 3),
        [0x60/4] = XY(5, 3), [0x64/4] = XY(8, 6),
        [0x68/4] = WORK, [0x6c/4] = 1920, [0x70/4] = 0x84e4e400,
        [0xa0/4] = 0x40000000, [0xa4/4] = 0x70016001,
        [0xa8/4] = IMAGE, [0xac/4] = 16, [0xb0/4] = 0x80e4e400,
        [0xc0/4] = 0x84001, [0xc4/4] = 0x8000, [0xc8/4] = 0x8000,
        [0xd8/4] = WORK, [0xdc/4] = 1920, [0xe0/4] = 0x80e4e400,
    };
    image[0] = 0xff000000;
    image[1] = 0xfffe0000;
    image[16] = 0xff00fe00;
    image[17] = 0xfffefe00;
    image[2] = image[18] = image[32] = 0xffffffff;
    uint32_t *d = work + 3 * 1920 + 5;
    uint64_t bytes;
    assert(sx7_blit(pool, r, &bytes) && bytes == 2 * 2 * 4 + 4 * 4 * 8);
    assert(!d[-1] && !d[4] && !d[1920 * 4]);
    assert(d[0] == image[0] && d[1] == 0xff7f0000 && d[2] == image[1] && d[3] == image[1]);
    assert(d[1920 + 1] == 0xff7f7f00 && d[3 * 1920 + 3] == image[17]);
    r[0xcc/4] = 0x40008000;
    assert(blit(pool, r) && d[0] == 0xff407f00);
    r[0xa0/4] = 0x40010001;
    assert(blit(pool, r) && d[0] == image[17]);
    r[0xa0/4] = 0x40000000;

    /* A two-column crop in the middle of a 32-pixel stride. Both filter
     * taps at each far edge must clamp to the crop, not the allocation. */
    uint32_t crop[64];
    memcpy(crop, r, sizeof(crop));
    crop[0x3c/4] = XY(4, 3);
    crop[0xa0/4] = 0x40040003;
    crop[0xa4/4] = 0x70056004;
    crop[0xac/4] = 32;
    crop[0xc0/4] = 0x84004;
    crop[0xcc/4] = 0;
    for (unsigned y = 3; y < 5; ++y) {
        image[y * 32 + 4] = image[(y - 3) * 16];
        image[y * 32 + 5] = image[(y - 3) * 16 + 1];
        image[y * 32 + 6] = 0xffffffff;
    }
    image[5 * 32 + 5] = 0xffffffff;
    assert(blit(pool, crop));
    assert(d[0] == image[0] && d[3] == image[1] && d[1921] == 0xff7f7f00);
    assert(d[3 * 1920 + 3] == image[17]);
    crop[0xac/4] = 31;
    assert(!blit(pool, crop));
    crop[0xac/4] = 32;
    crop[0xa4/4] = 0x70206004; /* Inclusive end exceeds pitch. */
    assert(!blit(pool, crop));
    /* Destination in the padding of a pair of short source rows. */
    r[0xcc/4] = 0;
    r[0xa8/4] = WORK + 3 * 1920 / 4;
    work[3 * 1920] = 0xff012345;
    assert(blit(pool, r) && d[0] == 0xff012345);
    r[0xa8/4] = IMAGE;
    d[0] = 0xfe331100;
    unsigned bad[][2] = {{0xa0, 0x40020000}, {0xa4, 0x70106001}, {0xa4, 0x70010fff},
                         {0xa8, WORK + 3 * 1920 / 4 + 1}, {0xa8, SURFACE_END / 16 - 1},
                         {0xc0, 0x81001}, {0xc0, 0x80001}, {0xc0, 0x4001}, {0xc0, 0xc4001}, {0xc4, 0x1000000}, {0xc8, 0}, {0xcc, 1},
                         {0x64, XY(7, 6)}, {0x24, 0xac000071}, {0x24, 0xa8100071},
                         {0x2c, 0x89192000}, {0x2c, 0x89890400}};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        uint32_t *reg = r + bad[i][0] / 4, old = *reg;
        *reg = bad[i][1];
        assert(!blit(pool, r) && d[0] == 0xfe331100);
        *reg = old;
    }
    /* Alignment arithmetic and strides from the stock TGE driver. */
    r[0x34/4] = r[0x38/4] = r[0x60/4] = XY(0, 315);
    r[0x40/4] = XY(1919, 449);
    r[0x64/4] = XY(1919, 764);
    r[0xa4/4] = 0x70bf606b;
    r[0xac/4] = 192;
    r[0xc0/4] = 0xa406b;
    r[0xc4/4] = (191 << 16) / 1919;
    r[0xc8/4] = (107 << 16) / 449;
    r[0xcc/4] = 0;
    image[192 * 108 - 1] = 0xffffffff;
    assert(blit(pool, r));
    assert(work[315 * 1920] == image[0] && (work[765 * 1920 - 1] >> 24) >= 245);
    assert(!work[315 * 1920 - 1] && !work[765 * 1920]);

    /* Compare every pixel across the internal span boundaries, including
     * opacity modulation on top of a partly transparent destination. */
    r[0x2c/4] |= 0x80;
    r[0xb0/4] |= 0x95;
    for (unsigned i = 0; i < 192 * 108; ++i) {
        image[i] = i * 0x8d693119u;
    }
    for (unsigned i = 0; i < 1920 * 450; ++i) {
        work[315 * 1920 + i] = i * 0x4456a3cbu;
    }
    assert(blit(pool, r));
    for (unsigned j = 0; j < 450; ++j) {
        unsigned y = j * r[0xc8/4];
        const uint32_t *a = image + (y >> 16) * 192;
        for (unsigned i = 0; i < 1920; ++i) {
            unsigned x = i * r[0xc4/4], k = x >> 16, pos = j * 1920 + i;
            uint32_t pixel = sx7a_filter(a + k, a + k + 192, 1, x & 65535u, y & 65535u);
            unsigned alpha = ((pixel >> 24) * 149 + 127) / 255;
            uint32_t expected = straight_over((pixel & 0xffffff) | (alpha << 24), pos * 0x4456a3cbu);
            assert(work[315 * 1920 + pos] == expected);
        }
    }
    assert(!work[315 * 1920 - 1] && !work[765 * 1920]);
}

/* The stock photo viewer in small. It clears a letterboxed thumbnail,
 * scales the decoded picture into it and moves the result to a page in
 * blocks. Both pictures sit in the video processor's frame memory. */
static void photo(uint8_t *pool, uint32_t *work)
{
    enum { W = 40, H = 24, PITCH = 48, TW = 20, TH = 16, TP = 32 };
    const uint32_t decoded = FRAMES + 0xa00000 / 16, bars = 0x80102030;
    uint32_t *picture = rectangle(pool, decoded, PITCH, 0, W, H);
    uint32_t *thumb = rectangle(pool, FRAMES, TP, 0, TW, TH);
    assert((uint8_t *)thumb == pool && picture && !rectangle(pool, FRAMES, TP, XY(TP - 1, 0), 2, 1));
    for (unsigned i = 0; i < PITCH * (H + 1); ++i) {
        picture[i] = i % PITCH < W && i < PITCH * H ? i * 0x1c4d6e33u : 0xffffffff;
    }
    for (unsigned i = 0; i < TP * TH; ++i) {
        thumb[i] = 0x55555555;
    }
    /* The fill keeps the clamp and scale flags of an earlier copy. */
    uint32_t r[64] = {
        [0x24/4] = 0xa4100052, [0x28/4] = 0xcc000000, [0x2c/4] = 0x80805000,
        [0x40/4] = XY(TW - 1, TH - 1), [0x64/4] = XY(TW - 1, TH - 1),
        [0x68/4] = FRAMES, [0x6c/4] = TP, [0x70/4] = 0x84e4e400,
        [0xa0/4] = 0x40000000, [0xa4/4] = XY(0x5000 | (W - 1), 0x4000 | (H - 1)),
        [0xa8/4] = decoded, [0xac/4] = PITCH, [0xb0/4] = 0x80e4e400,
        [0xc0/4] = 0x64000 | (H - 1), [0xe4/4] = bars,
    };
    assert(blit(pool, r));
    /* An unblended scaled copy replaces alpha too. */
    r[0x24/4] = 0xa4100051;
    r[0x2c/4] = 0x80800000;
    r[0x34/4] = r[0x38/4] = r[0x60/4] = XY(0, 2);
    r[0x40/4] = XY(TW - 1, 11);
    r[0x64/4] = XY(TW - 1, 13);
    r[0xc4/4] = ((W - 1) << 16) / (TW - 1);
    r[0xc8/4] = ((H - 1) << 16) / 11;
    assert(blit(pool, r));
    for (unsigned y = 0; y < TH; ++y) {
        for (unsigned x = 0; x < TP; ++x) {
            uint32_t expected = x < TW ? bars : 0x55555555;
            if (x < TW && y >= 2 && y < 14) {
                unsigned sx = x * r[0xc4/4], sy = (y - 2) * r[0xc8/4];
                const uint32_t *a = picture + (sy >> 16) * PITCH + (sx >> 16);
                expected = sx7a_filter(a, a + PITCH, 1, sx & 65535u, sy & 65535u);
            }
            assert(thumb[y * TP + x] == expected);
        }
    }
    /* The transition copies 5 x 5 blocks to the same place on the page. */
    memset(work, 0, SX7B_PAGE_BYTES);
    uint32_t move[64] = {
        [0x24/4] = 0xa0000051, [0x28/4] = 0xcc000000, [0x2c/4] = 0x80800000,
        [0x40/4] = XY(4, 4), [0x64/4] = XY(1919, 1079),
        [0x68/4] = WORK, [0x6c/4] = 1920, [0x70/4] = 0x84e4e400,
        [0xa8/4] = FRAMES, [0xac/4] = TP, [0xb0/4] = 0x80e4e400,
    };
    for (unsigned i = 0; i < 12; ++i) {
        move[0x38/4] = move[0x3c/4] = XY(i % 4 * 5, i / 4 * 5);
        assert(blit(pool, move));
    }
    for (unsigned y = 0; y < TH; ++y) {
        for (unsigned x = 0; x < TP; ++x) {
            assert(work[y * 1920 + x] == (x < TW && y < 15 ? thumb[y * TP + x] : 0));
        }
    }
    /* Neither end of the frame memory may leak into its neighbours. */
    const uint32_t first = thumb[0];
    const uint32_t outside[] = {FRAMES - 1, SX7A_FRAMES_END / 16 - 1, SX7A_FRAMES_END / 16, FIRST - 1};
    for (unsigned i = 0; i < 4; ++i) {
        assert(!rectangle(pool, outside[i], TP, 0, 5, 1));
        move[0x68/4] = outside[i];
        assert(!blit(pool, move));
    }
    assert(rectangle(pool, SX7A_FRAMES_END / 16 - 1, 4, 0, 4, 1));
    assert(!rectangle(pool, FRAMES, 4097, 0, 4097, 1) && !rectangle(pool, FRAMES, 4096, 1, 1, 4096));
    assert(rectangle(pool, FRAMES, 4096, 0, 4096, 4096) && thumb[0] == first);
}

/* The media player fills a narrow column with copies of one background image.
 * Its rows are padded far beyond the copied width and the last copy is cut
 * off. The padding depends on the image, not on the crop or the operation. */
static void background(uint8_t *pool, uint32_t *work, uint32_t *image)
{
    uint32_t r[64] = {
        [0x24/4] = 0xa0000051, [0x28/4] = 0xcc000000, [0x2c/4] = 0x80800000,
        [0x60/4] = XY(20, 5), [0x64/4] = XY(28, 94),
        [0x68/4] = WORK, [0x6c/4] = 1920, [0x70/4] = 0x84e4e400,
        [0xa8/4] = IMAGE, [0xac/4] = 48, [0xb0/4] = 0x80e4e400,
        [0xd8/4] = WORK, [0xdc/4] = 1920, [0xe0/4] = 0x80e4e400,
    };
    for (unsigned i = 0; i < 48 * 40; ++i) {
        image[i] = 0xff000000 | i;
    }
    for (unsigned y = 5; y < 95; y += 40) {
        r[0x34/4] = r[0x38/4] = XY(20, y);
        r[0x40/4] = XY(8, y + 40 > 95 ? 94 - y : 39);
        assert(blit(pool, r));
    }
    for (unsigned y = 0; y < 100; ++y) {
        for (unsigned x = 0; x < 40; ++x) {
            bool drawn = x >= 20 && x < 29 && y >= 5 && y < 95;
            assert(work[y * 1920 + x] == (drawn ? 0xff000000 | ((y - 5) % 40 * 48 + x - 20) : 0));
        }
    }
    /* A crop inside the image, by copying and by both kinds of blending. */
    static const uint32_t ops[][2] = {
        {0xa0000051, 0x80800000}, {0xa8000071, 0x89890400}, {0xa8000071, 0x89890700},
    };
    r[0x34/4] = r[0x38/4] = XY(20, 5);
    r[0x40/4] = XY(8, 9);
    for (unsigned i = 0; i < 3; ++i) {
        r[0x24/4] = ops[i][0];
        r[0x2c/4] = ops[i][1];
        r[0x3c/4] = XY(39, 30);
        work[5 * 1920 + 20] = work[14 * 1920 + 28] = 0;
        assert(blit(pool, r));
        assert(work[5 * 1920 + 20] == image[30 * 48 + 39] && work[14 * 1920 + 28] == image[39 * 48 + 47]);
        r[0x3c/4] = XY(40, 30); /* one column past the padding */
        assert(!blit(pool, r));
    }
    r[0x3c/4] = 0;
    r[0xac/4] = 47;
    assert(!blit(pool, r)); /* the driver pads rows to 16 pixels */
    memset(work, 0, 100 * 1920 * sizeof(*work));
    memset(image, 0, 48 * 40 * sizeof(*image));
}

/* Keep an independent copy of a premultiplied UI page. The producer may
 * reuse every byte as soon as the copy completes. Composite the saved
 * pixels over two different movie frames, first full size, then cropped. */
static void retained_overlay(uint8_t *pool, uint32_t *movie, uint32_t *ui)
{
    static const uint32_t colors[] = {0, 0x3f0a2f17, 0x80320b7a, 0xff11ccdd};
    static const uint32_t expected[][4] = {
        {0xff1377c9, 0xff1889ae, 0xff3b46de, 0xff11ccdd},
        {0xffb36129, 0xff917836, 0xff8b3b8e, 0xff11ccdd},
    };
    uint32_t *saved = rectangle(pool, ATLAS, 1920, 0, 1920, 1080);
    assert(saved);
    uint32_t r[64] = {
        [0x24/4] = 0xa0000051, [0x28/4] = 0xcc000000, [0x2c/4] = 0x80800000,
        [0x40/4] = XY(1919, 1079), [0x64/4] = XY(1919, 1079),
        [0x68/4] = ATLAS, [0x6c/4] = 1920, [0x70/4] = 0x84e4e400,
        [0xa8/4] = IMAGE, [0xac/4] = 1920, [0xb0/4] = 0x80e4e400,
        [0xd8/4] = ATLAS, [0xdc/4] = 1920, [0xe0/4] = 0x80e4e400,
    };
    for (unsigned i = 0; i < 1920 * 1080; ++i) {
        ui[i] = colors[(i + i / 1920) % 4];
    }
    uint64_t bytes;
    assert(sx7_blit(pool, r, &bytes) && bytes == 2 * SX7B_PAGE_BYTES);
    memset(ui, 0x55, SX7B_PAGE_BYTES);
    r[0x24/4] = 0xa8000071;
    r[0x2c/4] = 0x89890400;
    r[0x68/4] = r[0xd8/4] = WORK;
    r[0xa8/4] = ATLAS;
    for (unsigned f = 0; f < 2; ++f) {
        for (unsigned i = 0; i < 1920 * 1080; ++i) {
            movie[i] = expected[f][0];
        }
        if (f) {
            r[0x34/4] = r[0x38/4] = r[0x3c/4] = XY(59, 71);
            r[0x40/4] = XY(1664, 836);
        }
        assert(sx7_blit(pool, r, &bytes) && bytes == 12 * (f ? 1665 * 837 : 1920 * 1080));
        for (unsigned i = 0; i < 1920 * 1080; ++i) {
            unsigned x = i % 1920, y = i / 1920, k = (x + y) % 4;
            bool covered = !f || (x >= 59 && x < 1724 && y >= 71 && y < 908);
            assert(movie[i] == expected[f][covered ? k : 0]);
            assert(saved[i] == colors[k] && ui[i] == 0x55555555);
        }
    }
}

int main(void)
{
    row_intersections();
    over_rows();
    straight_rows();
    filter_rows();
    uint8_t *pool = calloc(1, SURFACE_END - SURFACE_ORIGIN + 4096);
    assert(pool);
    uint8_t *pages = pool + (SURFACE_BASE - SURFACE_ORIGIN);
    uint32_t *work = rectangle(pool, WORK, 1920, 0, 1920, 1080);
    uint32_t *image = rectangle(pool, IMAGE, 1920, 0, 1920, 1080);
    assert(work && image);
    /* Two columns of the same strided surface. The next row begins
     * inside the bounding range, but no source pixel is overwritten. */
    uint32_t copy[64] = {
        [0x24/4] = 0xa0000051, [0x28/4] = 0xcc000000, [0x2c/4] = 0x80800000,
        [0x38/4] = XY(2, 0), [0x40/4] = XY(1, 1), [0x64/4] = XY(1919, 1079),
        [0x68/4] = WORK, [0x6c/4] = 1920, [0x70/4] = 0x84e4e400,
        [0xa8/4] = WORK, [0xac/4] = 1920, [0xb0/4] = 0x80e4e400,
    };
    work[0] = 1; work[1921] = 2;
    uint64_t bytes;
    assert(sx7_blit(pool, copy, &bytes) && bytes == 32 && work[2] == 1 && work[1923] == 2);
    copy[0x38/4] = XY(1, 1);
    assert(!sx7_blit(pool, copy, &bytes) && !bytes && work[1921] == 2);
    memset(work, 0, 1924 * sizeof(*work));
    background(pool, work, image);
    uint32_t r[64] = {
        [0x24/4] = 0xa0000052, [0x28/4] = 0xcc000000, [0x2c/4] = 0x80805000,
        [0x40/4] = XY(1919, 413), [0x64/4] = XY(1919, 1079),
        [0x68/4] = WORK, [0x6c/4] = 1920, [0x70/4] = 0x84e4e400,
        [0xa8/4] = IMAGE, [0xac/4] = 1920, [0xb0/4] = 0x80e4e400,
        [0xd8/4] = WORK, [0xdc/4] = 1920, [0xe0/4] = 0x80e4e400,
        [0xe4/4] = 0x800000ff,
    };
    assert(sx7_blit(pool, r, &bytes) && bytes == 1920 * 414 * 4);
    assert(work[-1] == 0 && work[0] == 0x800000ff);
    assert(work[414 * 1920 - 1] == 0x800000ff && work[414 * 1920] == 0);
    r[0x24/4] = 0xa8000071;
    r[0x2c/4] = 0x89890700;
    r[0x3c/4] = XY(0, 42);
    image[42 * 1920] = 0x80ff0000;
    image[42 * 1920 + 1] = 0xffaabbcc;
    assert(blit(pool, r));
    assert(work[0] == 0xc0aa0055 && work[1] == 0xffaabbcc && work[2] == 0x800000ff);
    assert(straight_over(0x01aabbcc, 0x00ffffff) == 0x01aabbcc);
    r[0x3c/4] = XY(0, 667);
    assert(!blit(pool, r) && work[0] == 0xc0aa0055);

    /* The same image at three points in the input banner animation. */
    r[0x3c/4] = XY(0, 42);
    r[0x40/4] = XY(1, 0);
    r[0x2c/4] = 0x89890780;
    work[0] = 0;
    work[1] = 0xff000000;
    assert(blit(pool, r) && !work[0] && work[1] == 0xff000000);
    r[0xb0/4] = 0x80e4e480;
    assert(blit(pool, r) && work[0] == 0x40ff0000 && work[1] == 0xff555e66);
    r[0xb0/4] = 0x80e4e4ff;
    work[0] = 0;
    assert(blit(pool, r) && work[0] == 0x80ff0000 && work[1] == 0xffaabbcc);
    r[0x2c/4] = 0x89890480;
    assert(!blit(pool, r));
    r[0x2c/4] = 0x89890700;
    r[0xb0/4] = 0x80e4e400;

    /* Padded icon in a menu, drawn within an offset clip rectangle. */
    r[0x34/4] = r[0x38/4] = XY(1198, 97);
    r[0x3c/4] = 0;
    r[0x40/4] = XY(29, 17);
    r[0x60/4] = XY(1198, 96);
    r[0x64/4] = XY(1232, 115);
    r[0xac/4] = 32;
    image[0] = image[17 * 32 + 29] = 0xffccffff;
    image[30] = image[31] = 0xffff0000;
    uint32_t *icon = work + 97 * 1920 + 1198;
    assert(blit(pool, r));
    assert(icon[0] == image[0] && icon[17 * 1920 + 29] == image[0]);
    assert(icon[30] == 0x800000ff && icon[1920] == 0x800000ff);
    r[0xac/4] = 31;
    assert(!blit(pool, r));
    r[0xac/4] = 32;
    r[0x64/4] = XY(1226, 115);
    image[17 * 32 + 28] = 0xff112233;
    icon[17 * 1920 + 29] = 0xff000000;
    assert(blit(pool, r) && icon[17 * 1920 + 28] == 0xff112233);
    assert(icon[17 * 1920 + 29] == 0xff000000);
    r[0x64/4] = XY(1197, 115);
    assert(!blit(pool, r));
    /* A negative origin and nonzero clip advance both source axes,
     * without ever addressing a negative destination or changing opacity. */
    r[0x34/4] = r[0x38/4] = XY(0x1fff, 0x1ffe);
    r[0x60/4] = XY(2, 1);
    r[0x64/4] = XY(3, 2);
    r[0x2c/4] = 0x89890780;
    r[0xb0/4] = 0x80e4e480;
    image[3 * 32 + 3] = image[4 * 32 + 4] = 0xffff0000;
    uint32_t *corner = work + 1920 + 2;
    assert(blit(pool, r) && corner[0] == 0xc0aa0055 && corner[1921] == 0xc0aa0055);
    assert(corner[-1] == 0x800000ff && corner[1922] == 0x800000ff);
    r[0x34/4] = r[0x38/4] = XY(0x1f00, 0);
    assert(blit(pool, r) && corner[0] == 0xc0aa0055);
    r[0xa8/4] = SURFACE_END / 16u - 1;
    assert(!blit(pool, r));
    r[0xa8/4] = IMAGE;
    r[0x34/4] = r[0x38/4] = XY(0x2000, 0);
    assert(!blit(pool, r));
    r[0x60/4] = 0;
    r[0x64/4] = XY(1919, 1079);

    /* First visible 124 pixels of the 638-pixel menu at half opacity. */
    r[0x2c/4] = 0x89890780;
    r[0x34/4] = r[0x38/4] = XY(0, 420);
    r[0x3c/4] = XY(514, 0);
    r[0x40/4] = XY(123, 1);
    r[0xac/4] = 640;
    r[0xb0/4] = 0x80e4e480;
    image[513] = image[638] = 0xffff0000;
    image[514] = image[640 + 637] = 0xff00ff00;
    uint32_t *bar = work + 420 * 1920;
    assert(blit(pool, r) && bar[0] == 0x8000ff00 && bar[1920 + 123] == 0x8000ff00);
    assert(!bar[-1] && !bar[124] && !bar[1920 + 124]);
    r[0x3c/4] = XY(517, 0);
    assert(!blit(pool, r)); /* Extends into the next row. */
    /* A crop need not extend to the right padding. Check both axes. */
    r[0x3c/4] = XY(500, 0);
    assert(blit(pool, r) && bar[14] == 0x8000ff00);
    r[0x3c/4] = XY(514, 1);
    assert(blit(pool, r) && bar[123] == 0x8000ff00);
    r[0x3c/4] = XY(514, 0);
    r[0xa8/4] = SURFACE_END / 16u - 1;
    assert(!blit(pool, r));

    /* System Information uses 36 rows of a 638-wide padded image. */
    r[0x2c/4] = 0x89890700;
    r[0x34/4] = r[0x38/4] = r[0x60/4] = XY(0, 185);
    r[0x64/4] = XY(637, 220);
    r[0x3c/4] = XY(0, 19);
    r[0x40/4] = XY(637, 35);
    r[0xa8/4] = IMAGE;
    image[19 * 640] = image[54 * 640 + 637] = 0xff443322;
    image[19 * 640 + 638] = 0xffff0000;
    uint32_t *strip = work + 185 * 1920;
    assert(blit(pool, r));
    assert(strip[0] == 0xff443322 && strip[35 * 1920 + 637] == strip[0]);
    assert(strip[-1] == 0x800000ff && strip[638] == 0x800000ff && strip[36 * 1920] == 0x800000ff);
    r[0x3c/4] = XY(0, 1045);
    assert(!blit(pool, r));
    r[0x3c/4] = XY(0, 19);
    r[0xa8/4] = SURFACE_END / 16u - (54 * 640 / 4);
    assert(!blit(pool, r));
    r[0x60/4] = 0;
    r[0x64/4] = XY(1919, 1079);

    /* Full UHD Color notification. The driver copies an interior
     * rectangle from a 624-pixel stride, with 110 pixels to its right.
     * Verify the four corners, every interior pixel and untouched edges. */
    r[0x34/4] = r[0x38/4] = r[0x60/4] = XY(752, 460);
    r[0x64/4] = XY(1167, 619);
    r[0x3c/4] = XY(98, 37);
    r[0x40/4] = XY(415, 159);
    r[0xa8/4] = IMAGE;
    r[0xac/4] = 624;
    r[0xb0/4] = 0x80e4e4db;
    for (unsigned i = 0; i < 624 * 198; ++i) {
        image[i] = 0xff000000u | i;
    }
    uint32_t *popup = work + 460 * 1920 + 752;
    assert(blit(pool, r));
    for (unsigned y = 0; y < 160; ++y) {
        uint32_t *line = popup + y * 1920;
        assert(!line[-1] && !line[416]);
        for (unsigned x = 0; x < 416; ++x) {
            assert(line[x] == image[(37 + y) * 624 + 98 + x]);
        }
    }
    assert(!popup[-1920] && !popup[160 * 1920]);
    r[0x3c/4] = XY(209, 37);
    assert(!blit(pool, r));
    r[0x3c/4] = XY(98, 921);
    assert(!blit(pool, r));
    r[0x3c/4] = XY(98, 37);
    r[0xac/4] = 623;
    assert(!blit(pool, r));
    r[0xac/4] = 624;
    r[0xa8/4] = SURFACE_END / 16u - 624 * 196 / 4;
    assert(!blit(pool, r));
    r[0x60/4] = 0;
    r[0x64/4] = XY(1919, 1079);

    /* A8 coverage uses a byte pitch, including row padding. */
    uint8_t *glyph = pages + (ATLAS - FIRST) * 16u + 736 + 33;
    glyph[1] = 128;
    glyph[2] = glyph[736] = 255;
    r[0x2c/4] = 0x89192000;
    r[0x34/4] = r[0x38/4] = XY(19, 5);
    r[0x3c/4] = XY(33, 1);
    r[0x40/4] = XY(2, 1);
    r[0xa8/4] = ATLAS;
    r[0xac/4] = 736;
    r[0xb0/4] = 0x18e4e400;
    r[0xb4/4] = 0xe8e8e8;
    uint32_t *line = work + 5 * 1920 + 19;
    line[1] = 0xff000000;
    assert(blit(pool, r));
    assert(line[-1] == 0x800000ff && line[0] == 0x800000ff);
    assert(line[1] == 0xff747474 && line[2] == 0xffe8e8e8 && line[3] == 0x800000ff);
    assert(line[1920] == 0xffe8e8e8 && line[1921] == 0x800000ff);
    r[0x2c/4] = 0x89192080;
    line[1] = line[2] = 0xff000000;
    assert(blit(pool, r) && line[1] == 0xff000000 && line[2] == 0xff000000);
    r[0xb0/4] = 0x18e4e480;
    assert(blit(pool, r) && line[1] == 0xff3a3a3a && line[2] == 0xff747474);
    r[0xb0/4] = 0x18e4e4ff;
    line[1] = 0xff000000;
    assert(blit(pool, r) && line[1] == 0xff747474 && line[2] == 0xffe8e8e8);

    /* The menu enters from negative X. Clip the atlas and output together. */
    uint32_t saved[64];
    memcpy(saved, r, sizeof(r));
    r[0x60/4] = XY(0, 15);
    r[0x64/4] = XY(0, 15);
    uint32_t *edge = work + 15 * 1920;
    edge[0] = 0xff000000;
    r[0x34/4] = r[0x38/4] = XY(0x1e8a, 15);
    assert(blit(pool, r) && edge[0] == 0xff000000);
    r[0x34/4] = r[0x38/4] = XY(0x1fff, 15);
    assert(blit(pool, r) && edge[0] == 0xff747474);
    assert(edge[-1] == 0x800000ff && edge[1] == 0x800000ff && edge[1920] == 0x800000ff);
    r[0x34/4] = r[0x38/4] = XY(0, 14);
    assert(blit(pool, r) && edge[0] == 0xffe8e8e8);
    assert(edge[-1920] == 0x800000ff && edge[1] == 0x800000ff);
    r[0x34/4] = r[0x38/4] = XY(0x3fff, 15);
    assert(!blit(pool, r));
    r[0x34/4] = r[0x38/4] = XY(0x1e8a, 15);
    r[0x64/4] = XY(0, 14);
    assert(!blit(pool, r));
    r[0x64/4] = XY(1920, 15);
    assert(!blit(pool, r));
    r[0x64/4] = XY(1919, 15);
    r[0xa8/4] = FIRST;
    assert(!blit(pool, r));
    memcpy(r, saved, sizeof(r));
    r[0x24/4] = 0xa0000051;
    r[0x2c/4] = 0x80800000;
    r[0x3c/4] = r[0x38/4];
    r[0x68/4] = FIRST;
    r[0xa8/4] = WORK;
    r[0xac/4] = 1920;
    r[0xb0/4] = 0x80e4e400;
    assert(blit(pool, r));
    uint32_t *display = (uint32_t *)pages + 5 * 1920 + 19;
    assert(!memcmp(display, line, 3 * sizeof(*line)) && !display[-1] && !display[3]);

    r[0x24/4] = 0xa8000071;
    r[0x2c/4] = 0x89192000;
    r[0x68/4] = WORK;
    r[0x3c/4] = XY(33, 1);
    r[0xa8/4] = ATLAS;
    r[0xac/4] = 736;
    line[1] = 0xff010203;
    assert(!blit(pool, r)); /* ARGB format on a mask operation */
    r[0xb0/4] = 0x18e4e400;
    r[0xac/4] = 35;
    assert(!blit(pool, r));
    r[0xac/4] = 736;
    r[0xa8/4] = FIRST;
    assert(!blit(pool, r));
    r[0xa8/4] = SURFACE_END / 16u - 1;
    assert(!blit(pool, r));
    r[0xa8/4] = WORK + (5 * 1920 + 16) / 4;
    r[0x3c/4] = XY(12, 0);
    assert(!blit(pool, r));
    assert(line[1] == 0xff010203);
    /* A single overlapping byte must also reject the entire draw. */
    r[0x3c/4] = XY(23, 0);
    assert(!blit(pool, r) && line[1] == 0xff010203);
    r[0x3c/4] = XY(24, 0);
    assert(blit(pool, r));
    assert(!rectangle(pool, WORK, 1920, XY(1919, 1079), 2, 1));
    assert(!rectangle(pool, WORK, 1936, 0, 1920, 414));
    assert(!rectangle(pool, SURFACE_END / 16u - 1, 1920, 0, 5, 1));
    memset(work, 0, SX7B_PAGE_BYTES);
    memset(image, 0, 192 * 108 * 4);
    scale_test(pool, work, image);
    photo(pool, work);
    retained_overlay(pool, work, image);
    free(pool);
    return 0;
}
