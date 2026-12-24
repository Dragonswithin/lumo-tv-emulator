/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cube maps and depth textures (hardware/lumo-sampling.h) in synthetic pixel
 * programs. sx7a_pixel.c covers plain images and the programs themselves. */
#include "sx7a_bundles.h"

static uint32_t pages[SX7_PIXEL_SAMPLERS][SX7_MIP_PAGES];
static unsigned levels[SX7_PIXEL_SAMPLERS][SX7_LEVELS];
static SX7Texture texture;

/* Run a program that returns unit 0 at the first varying. */
static void sample(bool cube)
{
    begin();
    varying(cube ? 2 : 0, 0, cube ? 3 : 1, 0, 15, cube ? X | Y | Z : X | Y);
    unsigned at = sampler(0);
    set(now.words, at + 24, 5, cube ? 31 : 0);
    vector(true, 31, TEXEL, SAME, 0, 0, 0, XYZW);
    end(true);
}

static bool fetch(void)
{
    input.texture = &texture;
    input.pages = (const uint32_t (*)[SX7_MIP_PAGES])pages;
    input.levels = (const unsigned (*)[SX7_LEVELS])levels;
    return sx7_texture(&mem, ROOT, STATE + 512, &texture) &&
           sx7_map_mips(&mem, &texture, ROOT, pages[0], levels[0]) && decode() && run(15);
}

/* Every texel names its face and place. One direction per face must find the
 * same place on it, along OpenGL's axes. */
static void cube_map(void)
{
    static const float direction[6][3] = {
        {2, 1.5f, -0.5f}, {-2, 1.5f, 0.5f}, {0.5f, 2, -1.5f}, {0.5f, -2, 1.5f}, {0.5f, 1.5f, 2}, {-0.5f, 1.5f, -2}
    };
    for (unsigned first = 0; first < 6; first += 2) {
        sample(true);
        image(0, 0, 0, 0, 0);
        uint32_t *t = ram + (STATE + 1024) / 4;
        set(t, 16, 15, 0);
        set(t, 32 + 9, 1, 1);
        set(t, 64 + 8, 1, 0);
        set(t, 86, 13, 4);
        set(t, 99, 13, 4);
        set(t, 6 * 32 + 13, 2, 3);                      /* tiled */
        for (unsigned i = 0; i < 6 * 16; ++i) {
            unsigned x = i % 4, y = i / 4 % 4, face = i / 16;
            ram[IMAGES / 4 + 256 * face + sx7_texel(x, y)] = 0xff000000 | face << 16 | x << 8 | y;
        }
        input = (SX7PixelInput){0};
        for (unsigned k = 0; k < 3; ++k) {
            float a = direction[first][k], b = direction[first + 1][k];
            quad(k, a, b, a, b);
        }
        assert(fetch());
        expect(0, first / 255.0f, (first + 1) / 255.0f, first / 255.0f, (first + 1) / 255.0f);
        expect(1, 2 / 255.0f, 2 / 255.0f, 2 / 255.0f, 2 / 255.0f);
        expect(2, 0, 0, 0, 0);
    }
}

/* The value keeps more than eight bits, also between two texels. */
static void depth_image(void)
{
    sample(false);
    image(0, 0x5a123456, 0x00abcdef, 0x00800000, 0x00ffffff);
    uint32_t *t = ram + (STATE + 1024) / 4;
    set(t, 0, 6, SX7_TEX_Z24X8);
    const float a = 0x123456 / 16777215.0f, b = 0xabcdef / 16777215.0f, c = 0x800000 / 16777215.0f;
    input = (SX7PixelInput){0};
    quad(0, 0.25f, 0.75f, 0.25f, 0.75f);
    quad(1, 0.25f, 0.25f, 0.75f, 0.75f);
    assert(fetch());
    for (unsigned k = 0; k < 3; ++k) {
        expect(k, a, b, c, 1);
    }
    expect(3, 1, 1, 1, 1);
    set(t, 64 + 11, 2, 0);                              /* linear */
    quad(0, 0.5f, 0.5f, 0.5f, 0.5f);
    quad(1, 0.25f, 0.25f, 0.5f, 0.5f);
    assert(fetch());
    expect(0, (a + b) / 2, (a + b) / 2, (a + b + c + 1) / 4, (a + b + c + 1) / 4);
}

int main(void)
{
    (void)sx7_batch;
    (void)sx7_primitives;
    (void)prepare_tiles;
    (void)clear_tiles;
    cube_map();
    depth_image();
    return 0;
}
