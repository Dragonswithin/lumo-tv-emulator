/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic Mali-400 draws whose values are infinite or not a number.
 *
 * An app's own arithmetic can leave such values in its vertices, colors and
 * uniforms, for example a progress bar for a stream without a length. The
 * hardware goes on with them, and a job that fails instead costs the app its
 * whole picture. A triangle with such a corner has to disappear alone. Colors,
 * opacity and texture coordinates follow the rules in lumo-draw.h and
 * lumo-texture.h, in the expression evaluator as well as in the general
 * interpreter. One case still fails: a vertex program that reads a constant
 * nobody wrote. The jobs come from sx7a_jobs.h. */
#include <stdlib.h>

#include "sx7a_jobs.h"

enum { NONE = 21, ORANGE = 0xffff8000 };

static const float bad[] = {NAN, INFINITY, -INFINITY};

/* The color is a varying. Dividing it by a w of one changes nothing but
 * selects the general interpreter. */
static void shade_varying(bool general)
{
    shade(false);
    set(ram + FRAGMENT / 4, 32, 2, general ? 3 : 0);
}

/* Four corners of one rectangle, and a draw of several that share no vertex. */
static void box(unsigned output, unsigned index, float x0, float y0, float x1, float y1)
{
    for (unsigned i = 0; i < 4; ++i) {
        vertex(output, 4 * index + i, i == 1 || i == 2 ? x1 : x0, i >= 2 ? y1 : y0, 0, 1);
    }
}

static bool boxes(unsigned count, unsigned outputs)
{
    uint32_t position = RESULTS + 1024 * (outputs - 1);
    for (unsigned i = 0; i < 3 * count; ++i) {
        const uint32_t pair[] = {0x00010000, 0x00000002, 0x00030002};
        ram[INDICES / 4 + i] = pair[i % 3] + i / 3 * 0x00040004;
    }
    list();
    command(0x2600, 0x1000010b);
    command(STATE, 0x80000000 | position >> 4);
    command(position, 0x10000100);
    command(INDICES, 0x10000101);
    command(6 * count << 24, 0x200000 | SX7_TRIANGLES << 16);
    ram[STATE / 4 + 8] = 0xf807;
    return finish(outputs, 4 * count, true) && raster.count == count;
}

/* One triangle around the frame. No pixel center lies on its edges, where a
 * weight of zero would turn infinity into something else. */
static void around(unsigned output)
{
    vertex(output, 0, -1, -1, 0, 1);
    vertex(output, 1, 40, -1, 0, 1);
    vertex(output, 2, -1, 40, 0, 1);
}

static bool all(uint32_t color)
{
    for (unsigned i = 0; i < 256; ++i) {
        if (pass.pixels[i] != color) {
            return false;
        }
    }
    return true;
}

/* A rectangle without a place, between two others in the same draw. */
static void lost_rectangle(void)
{
    begin(1);
    shade(true);
    box(0, 0, 1, 1, 5, 5);
    box(0, 1, NAN, NAN, NAN, NAN);
    box(0, 2, 8, 8, 14, 12);
    assert(boxes(3, 1) && raster.counts.rectangles == 2 && lit() == 16 + 24);
    assert(at(1, 1) == ORANGE && at(4, 4) == ORANGE && at(8, 8) == ORANGE && at(13, 11) == ORANGE);
    assert(pass.touched[0]);
    box(0, 0, NAN, NAN, NAN, NAN);
    assert(boxes(1, 1) && !lit() && !pass.touched[0]);
}

/* A fan of two triangles that share corners 0 and 2. One value of one corner
 * removes only the triangles that use it, and a tile that nothing else covers
 * counts as untouched. Depth matters if the draw writes or tests it. The forms
 * are a flat draw, one in perspective and one with depth. */
static void corners(void)
{
    for (unsigned n = 0; n < 3 * 3 * 16; ++n) {
        unsigned form = n / 48, corner = n % 4, component = n / 4 % 4;
        begin(1);
        shade(true);
        if (form == 2) {
            ram[STATE / 4 + 3] = 0x3f;
        }
        for (unsigned i = 0; i < 4; ++i) {
            float p[] = {16 * (i == 1 || i == 2), 16 * (i >= 2), 0.5f, form == 1 ? 0.5f : 1};
            if (i == corner) {
                p[component] = bad[n / 16 % 3];
            }
            vertex(0, i, p[0], p[1], p[2], p[3]);
        }
        assert(arrays(SX7_TRIANGLE_FAN, 4, 1, 0));
        bool whole = component == 2 && form != 2;
        assert((at(12, 2) == ORANGE) == (whole || corner == 3));
        assert((at(2, 12) == ORANGE) == (whole || corner == 1));
        assert(lit() == (whole ? 256 : 0) || (!whole && corner % 2 && (lit() == 120 || lit() == 136)));
        assert(pass.touched[0] == (whole || corner % 2));
    }
    /* Finite depths whose products leave the range of a float. */
    for (unsigned general = 0; general < 2; ++general) {
        begin(1);
        shade(true);
        ram[STATE / 4 + 3] = 0x3f;
        around(0);
        for (unsigned i = 0; i < 3; ++i) {
            ram[ATTRIBUTES / 4 + 4 * i + 2] = bits(i ? -1e38f : 2e38f);
            ram[ATTRIBUTES / 4 + 4 * i + 3] = bits(general ? 0.5f : 1);
        }
        assert(arrays(SX7_TRIANGLES, 3, 1, 0) && all(ORANGE) && raster.general.count == general);
    }
}

static void points_and_lines(void)
{
    begin(1);
    shade(true);
    vertex(0, 0, 4, 4, 0, 1);
    vertex(0, 1, NAN, 8, 0, 1);
    vertex(0, 2, 12, 12, 0, 1);
    assert(arrays(SX7_POINTS, 3, 1, 4) && lit() == 32);
    assert(arrays(SX7_LINE_STRIP, 3, 1, 1) && !lit());
    /* Sizes from the vertex program. */
    begin(2);
    shade(true);
    ram[OUTPUTS / 4 + 1] = 0x2021;
    for (unsigned i = 0; i < 4; ++i) {
        vertex(0, i, i < 3 ? bad[i] : 2, 0, 0, 0);
        vertex(1, i, 2 + 4 * i, 2 + 4 * i, 0, 1);
    }
    assert(arrays(SX7_POINTS, 4, 2, 0) && lit() == 4 && at(14, 14) == ORANGE);
}

static void colors(void)
{
    for (unsigned general = 0; general < 2; ++general) {
        begin(2);
        shade_varying(general);
        around(1);
        for (unsigned i = 0; i < 3; ++i) {
            vertex(0, i, NAN, INFINITY, -INFINITY, 1);
        }
        assert(arrays(SX7_TRIANGLES, 3, 2, 0) && raster.general.count == general);
        assert(all(0xff00ff00));
    }
    /* A constant color, as a rectangle and as a triangle. */
    begin(1);
    shade(true);
    ram[CONSTANTS / 4] = 0x7c007e00;
    ram[CONSTANTS / 4 + 1] = 0x3c00fc00;
    box(0, 0, 0, 0, 16, 16);
    assert(boxes(1, 1) && all(0xff00ff00));
    around(0);
    assert(arrays(SX7_TRIANGLES, 3, 1, 0) && all(0xff00ff00));
}

/* A 16 x 16 image in texels, clamped at its edges, times uniform 4. A bundle
 * at `fs` samples it. The lowest byte of a texel is its number. */
static void sample(uint32_t *fs, bool general, uint16_t opacity)
{
    uint32_t *t = ram + DESCRIPTOR / 4;
    set(fs, 0, 5, 7);
    set(fs, 5, 1, 1);
    set(fs, 7, 12, 1 | 2 | 4 | 8);
    set(fs, 32, 2, general ? 3 : 0);
    set(fs, 32 + 5, 2, general ? 2 : 1);
    set(fs, 32 + 10, 4, 15);
    set(fs, 32 + 24, 4, 15);
    set(fs, 32 + 28, 4, 15);
    set(fs, 66 + 42, 20, 0x39001);
    set(fs, 128 + 25, 16, 4);
    set(fs, 169, 4, 14);
    set(fs, 173, 8, 0xe4);
    set(fs, 183, 4, 15);
    set(fs, 201, 4, 15);
    ram[STATE / 4 + 9] = FRAGMENT | 7;
    ram[STATE / 4 + 11] = ROWS | 1;
    ram[CONSTANTS / 4 + 2] = opacity;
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
        ram[IMAGE / 4 + i] = 0x80202000 | i;
    }
}

/* A rectangle that shows the image pixel by pixel. The diagonal does not meet
 * the center of a pixel. The forms use the optimized evaluator, the expression,
 * which an opacity just above one asks for, and the general interpreter. */
static void picture(unsigned form)
{
    begin(2);
    sample(ram + FRAGMENT / 4, form == 2, form == 1 ? 0x3c01 : 0x3c00);
    box(1, 0, 0, 0, 16, 15);
    box(0, 0, 0, 0, 16, 15);
}

static bool drawn_as(unsigned form)
{
    static const SX7Fragment evaluators[] = {SX7_FS_SAMPLE, SX7_FS_PROGRAM, SX7_FS_GENERAL};
    return boxes(1, 2) && raster.draws[0].fragment == evaluators[form];
}

/* One axis loses its slope at one end or both. It then shows the first or the
 * last texel, and the other axis goes on. This also holds when the filter
 * depends on the size of a pixel in texels. */
static void coordinates(void)
{
    assert(sx7_finite(NAN) == 0 && sx7_finite(-2.5) == -2.5);
    assert(sx7_finite(INFINITY) == 1e30 && sx7_finite(-INFINITY) == -1e30);
    for (unsigned n = 0; n < 3 * 3 * 2 * 3 * 3; ++n) {
        unsigned form = n % 3, ends = 1 + n / 3 % 3, axis = n / 9 % 2;
        float value = bad[n / 54];
        picture(form);
        set(ram + DESCRIPTOR / 4, 64 + 11, 2, 1 + n / 18 % 3);
        for (unsigned i = 0; i < 4; ++i) {
            if (ends >> (axis ? i >= 2 : i == 1 || i == 2) & 1) {
                ram[ATTRIBUTES / 4 + 4 * i + axis] = bits(value);
            }
        }
        assert(drawn_as(form));
        for (unsigned i = 0; i < 15 * 16; ++i) {
            unsigned texel = value > 0 ? 255 : 0, mask = axis ? 0xf0 : 0x0f;
            assert(pass.pixels[i] == (0x80202000 | (texel & mask) | (i & ~mask)));
        }
    }
}

/* Finite coordinates that no float can hold once the image or the corners'
 * weights scale them. The smaller one gets there in the middle of a quad of
 * pixels, in the tenth column. */
static void steep(void)
{
    for (unsigned n = 0; n < 2 * 2 * 3 * 3; ++n) {
        bool repeat = n / 9 & 1;
        picture(n % 3);
        uint32_t *t = ram + DESCRIPTOR / 4;
        set(t, 32 + 7, 1, 0);
        set(t, 64 + 11, 2, 1 + n / 3 % 3);
        set(t, 64 + 13, 3, repeat ? SX7_REPEAT : SX7_EDGE);
        box(0, 0, 0, 0, n >= 18 ? 2.5e36f : 3e38f, 0.9375f);
        assert(drawn_as(n % 3));
        for (unsigned i = 0; i < 15 * 16; ++i) {
            assert(pass.pixels[i] >> 4 == (0x8020200 | i / 16) && (repeat || (pass.pixels[i] & 15) == 15));
        }
    }
}

/* Three images of one color each. The program reads the level from the third
 * coordinate, or adds that to the level for the slope, which is one here. */
static void levels(void)
{
    enum { RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff };
    static const uint32_t expected[2][3] = {{GREEN, BLUE, RED}, {RED, BLUE, RED}};
    for (unsigned n = 0; n < 2 * 2 * 3; ++n) {
        bool general = n & 1, direct = n & 2;
        uint32_t *fs = ram + FRAGMENT / 4, *t = ram + DESCRIPTOR / 4;
        begin(2);
        set(fs, 0, 5, 3);
        set(fs, 7, 12, 1);
        set(fs, 19, 6, 7);
        set(fs, 32 + 5, 2, 3);
        set(fs, 32 + 10, 4, 15);
        set(fs, 32 + 24, 4, 3);
        set(fs, 32 + 28, 4, 15);
        sample(fs + 3, general, 0x3c00);
        set(fs + 3, 66, 6, 3 * 4 + 2);
        set(fs + 3, 66 + 17, 1, direct);
        set(fs + 3, 66 + 18, 1, 1);
        ram[STATE / 4 + 9] = FRAGMENT | 3;
        set(t, 32 + 7, 1, 0);
        set(t, 52, 8, 32);
        set(t, 222 + 26, 26, (IMAGE + 1024) >> 6);
        set(t, 222 + 52, 26, (IMAGE + 1536) >> 6);
        for (unsigned i = 0; i < 448; ++i) {
            ram[IMAGE / 4 + i] = i < 256 ? RED : i < 384 ? GREEN : BLUE;
        }
        box(1, 0, 0, 0, 16, 15);
        box(0, 0, 0, 0, 2, 1);
        for (unsigned i = 0; i < 4; ++i) {
            ram[ATTRIBUTES / 4 + 4 * i + 2] = bits(bad[n / 4]);
        }
        assert(boxes(1, 2) && raster.general.count == general);
        for (unsigned i = 0; i < 15 * 16; ++i) {
            assert(pass.pixels[i] == expected[direct][n / 4]);
        }
    }
}

/* The hardware saturates the finished color, not the opacity. */
static void opacity(void)
{
    assert(sx7_clampf(NAN, -1, 5) == -1 && sx7_clampf(9, -1, 5) == 5 && sx7_clampf(3, -1, 5) == 3);
    static const struct { uint16_t opacity; uint32_t color; } forms[] = {
        {0x3800, 0x40101004}, {0x3c00, 0x80202007}, {0x4000, 0xff40400e}, {0x7c00, 0xffffffff},
        {0x7e00, 0}, {0xbc00, 0}, {0xfc00, 0}, {0, 0},
    };
    for (unsigned n = 0; n < 2 * sizeof(forms) / sizeof(*forms); ++n) {
        begin(2);
        sample(ram + FRAGMENT / 4, n & 1, forms[n / 2].opacity);
        box(1, 0, 0, 0, 16, 16);
        box(0, 0, 7, 0, 7, 0);
        assert(boxes(1, 2) && raster.general.count == (n & 1));
        for (unsigned i = 0; i < 256; ++i) {
            for (unsigned k = 0; k < 32; k += 8) {
                int got = pass.pixels[i] >> k & 255, wanted = forms[n / 2].color >> k & 255;
                assert(abs(got - wanted) <= 1);
            }
        }
    }
}

/* Every place where a unit takes an operand. The second constant row does
 * not exist, which matters only to a unit that runs and reads it. */
static void constants(void)
{
    static const uint8_t selectors[] = {0, 5, 10, 15, 22, 27, 32, 37, 106, 111};
    const SX7Vec attributes[16] = {{{1, 1, 1, 1}}};
    SX7Vec varying[16];
    for (unsigned n = 0; n < sizeof(selectors) * 4; ++n) {
        SX7VertexProgram p = {.length = 1, .rows = 1};
        uint32_t *code = p.code[0];
        unsigned at = selectors[n / 4], unit = at < 38 ? at - (at % 10 == 5 || at % 10 == 7 ? 5 : 0) : at;
        for (unsigned i = 0; i < sizeof(selectors); ++i) {
            set(code, selectors[i], 5, NONE);
        }
        set(code, 71, 12, 0xfff);                       /* no result is stored */
        set(code, 62, 1, 1);
        set(code, 86, 4, 9);
        set(code, 103, 3, 2);
        set(code, unit, 5, 0);
        set(code, at, 5, 12 + n % 4);
        assert(sx7_vertex(&p, attributes, varying, &(unsigned){512}));
        set(code, 46, 9, 1);
        assert(!sx7_vertex(&p, attributes, varying, &(unsigned){512}));
        set(code, unit, 5, NONE);
        assert(sx7_vertex(&p, attributes, varying, &(unsigned){512}));
        /* The pass unit's clamp takes both bounds from the row. */
        set(code, 111, 5, 0);
        assert(sx7_vertex(&p, attributes, varying, &(unsigned){512}));
        set(code, 103, 3, 6);
        assert(!sx7_vertex(&p, attributes, varying, &(unsigned){512}));
        set(code, 46, 9, 0);
        assert(sx7_vertex(&p, attributes, varying, &(unsigned){512}));
        set(code, 46, 9, 1);
        set(code, 111, 5, NONE);
        assert(sx7_vertex(&p, attributes, varying, &(unsigned){512}));
    }
}

int main(void)
{
    /* sx7a_raster.c covers batch pairing and the tile writeback. */
    (void)sx7_batch;
    (void)prepare_tiles;
    (void)clear_tiles;
    lost_rectangle();
    corners();
    points_and_lines();
    colors();
    coordinates();
    steep();
    levels();
    opacity();
    constants();
    return 0;
}
