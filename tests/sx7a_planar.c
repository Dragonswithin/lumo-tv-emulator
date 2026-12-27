/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Assemble a three-plane matrix program, then compare its complete
 * framebuffer and remaining work budget with the quad interpreter. */
#include "sx7a_bundles.h"

static const uint8_t *read_page(void *opaque, uint32_t addr)
{
    assert(opaque == ram && !(addr & 4095));
    return addr < sizeof(ram) ? (const uint8_t *)ram + addr : NULL;
}

/* The three samples are gathered in register 2. Offset them and
 * multiply the first by a uniform column in the combine unit. The
 * following two bundles forward their products to vector adders. */
static void matrix_program(unsigned unit, bool opaque)
{
    begin();
    for (unsigned i = 0; i < 3; ++i) {
        varying(0, 0, 1, 0, 15, X | Y);
        sampler((unit + i) % 3);
        if (i == 2) {
            load(0, 2, 0);
        }
        vector(false, 31, TEXEL, 0, 0, 0, 2, 1u << i);
        if (i == 2) {
            unsigned op = vector(true, 0, 2, SAME, UNIFORM, SAME, 2, X | Y | Z);
            set(now.words, op + 27, 1, 1); /* negate second input */
            unsigned at = pipe(PIPE_COMBINE);
            set(now.words, at, 2, 3);
            set(now.words, at + 2, 8, SAME);
            set(now.words, at + 10, 4, C1);
            set(now.words, at + 16, 6, 2 * 4);
            set(now.words, at + 22, 4, X | Y | Z);
            constant(1, 1.164f, 1.164f, 1.164f, 0);
        }
        end(false);
    }
    for (unsigned i = 1; i <= 2; ++i) {
        load(0, 2, i);
        vector(false, 0, 2, i * 0x55, UNIFORM, SAME, 3, 0);
        unsigned at = vector(true, 0, 3, SAME, 0, SAME, 0, X | Y | Z);
        set(now.words, at + 43, 1, 1);
        if (i == 2) {
            scalar(true, 31, 4 * C0 + 1, 0, 3);
            constant(0, 0, opaque, 0, 0);
        }
        end(i == 2);
    }
}

static SX7Draw *planes(unsigned unit, bool opaque)
{
    matrix_program(unit, opaque);
    SX7Draw *d = scene();
    ram[STATE / 4 + 11] |= 2; /* four uniform rows */
    float values[3][4] = {{0.0625f, 0.5f, 0.5f, 0}, {0, -0.21f, 2.11f, 0}, {1.79f, -0.53f, 0, 0}};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned k = 0; k < 4; ++k) {
            set(ram + DATA / 4, 64 * i + 16 * k, 16, half(values[i][k]));
        }
        image(i, 0, 0, 0, 0);
        uint32_t *t = ram + (STATE + 1024 + i * 64) / 4;
        set(t, 0, 6, SX7_TEX_L8);
        set(t, 16, 15, 16);
        set(t, 64 + 11, 2, 0);
        set(t, 86, 13, i == unit ? 15 : 7);
        set(t, 99, 13, i == unit ? 13 : 6);
        set(t, 222, 26, (IMAGES + 512 * i) >> 6);
    }
    for (unsigned k = 0; k < 1536; ++k) {
        ((uint8_t *)ram)[IMAGES + k] = rand() & 255;
    }
    assert(prepare(d) && d->fragment == SX7_FS_GENERAL);
    return d;
}

static SX7Pass pass;
static const uint32_t clear[7] = {[6] = 0x54321076};

static void compare(bool fast)
{
    uint32_t want[4096];
    unsigned size = pass.width * pass.height;
    assert(size <= 4096);
    mem.page = NULL; /* force the interpreter */
    raster.general.mapped = 0;
    assert(sx7_render(&mem, &pass, &raster, clear));
    assert(!raster.counts.rectangles && raster.counts.triangles == 1);
    unsigned left = raster.general.budget;
    memcpy(want, raster.pixels, size * 4);
    mem.page = read_page;
    raster.general.mapped = 0;
    assert(sx7_render(&mem, &pass, &raster, clear));
    assert(raster.counts.rectangles == fast && raster.counts.triangles == !fast);
    assert(raster.counts.general_programs == 1);
    assert(!memcmp(want, raster.pixels, size * 4));
    assert(raster.general.budget == left);
}

static void varied(void)
{
    srand(488);
    for (unsigned n = 0; n < 512; ++n) {
        SX7Draw *d = planes(n % 3, true);
        pass.width = 9 + rand() % 54;
        pass.height = 9 + rand() % 54;
        d->clip = (SX7Scissor){rand() % 7, rand() % 7, pass.width - rand() % 5, pass.height - rand() % 5};
        if (n & 1) {
            memcpy(d->indices, (uint16_t[]){0, 1, 3, 2, 3, 1}, sizeof(d->indices));
        }
        int left = rand() % 17 - 9, top = rand() % 17 - 9;
        for (unsigned i = 0; i < 4; ++i) {
            int x = i == 1 || i == 2, y = i >= 2;
            d->vertices[i].position = (SX7Vec){{left + x * (int)pass.width, top + y * (int)pass.height, 0, 1}};
            d->vertices[i].varying[0] = (SX7Vec){{x ^ ((n >> 1) & 1), y ^ ((n >> 2) & 1), 0, 0}};
        }
        /* Random coefficients and offsets plus the original values. */
        SX7General *g = &raster.general;
        if (n > 7) {
            for (unsigned i = 0; i < 12; ++i) {
                g->uniforms[i] = (rand() % 1024 - 512) / 256.0f;
            }
        }
        for (unsigned k = 0; k < 3; ++k) {
            SX7Texture *t = &g->draws[0].texture[k];
            t->tiled = rand() % 2;
            t->nearest = t->min_nearest = rand() % 2;
            t->width = 1 + rand() % 16;
            t->height = 1 + rand() % 16;
            t->pitch = t->tiled ? 16 : t->width + rand() % 17;
        }
        compare(true);
    }
}

static void bounds(void)
{
    planes(2, true);
    pass.width = pass.height = 16;
    SX7General *g = &raster.general;
    SX7Texture *t = &g->draws[0].texture[2];
    /* Non-contiguous physical pages. Both taps can cross a page
     * boundary, including in the middle of one tile. */
    ram[TABLE / 4 + 6] = 7 * 4096 | 7;
    ram[TABLE / 4 + 7] = 6 * 4096 | 7;
    t->address = IMAGES + 4096 - 64;
    for (unsigned i = 0; i < 256; ++i) {
        unsigned physical = (t->address + i) ^ 4096;
        ((uint8_t *)ram)[physical] = i * 133u;
    }
    compare(true);
    t->tiled = true;
    compare(true);
    t->width = 1;
    compare(true);
    t->width = 15;
    compare(true);
    unsigned room = SX7_GENERAL_LIMIT - g->budget, work = SX7_WORK_LIMIT;
    assert(room);
    g->budget = room;
    assert(sx7_render_sample(&mem, &pass, &raster, clear, &work) && !g->budget);
    g->budget = room - 1;
    assert(!sx7_render_sample(&mem, &pass, &raster, clear, &work) && !g->budget);
    /* No fast tap may bypass the GPU's read permission. */
    g->mapped = 0;
    ram[TABLE / 4 + 7] &= ~2u;
    assert(!sx7_render(&mem, &pass, &raster, clear));
}

static void fallback(void)
{
    planes(0, false); /* alpha is zero */
    compare(false);
    SX7Draw *d = planes(1, true);
    SX7General *g = &raster.general;
    SX7Texture *t = &g->draws[0].texture[0];
    d->blend = SX7_OVER;
    compare(false);
    d->blend = SX7_REPLACE;
    t->format = SX7_TEX_I8;
    compare(false);
    t->format = SX7_TEX_L8;
    t->wrap[1] = SX7_REPEAT;
    compare(false);
    t->wrap[1] = SX7_EDGE;
    t->min_nearest = true;
    compare(false);
    t->min_nearest = false;
    d->vertices[1].position.c[3] = 0.5f;
    compare(false);
    d->vertices[1].position.c[3] = 1;
    d->vertices[0].position.c[0] = d->vertices[3].position.c[0] = 0.25f;
    compare(false);
    d->vertices[0].position.c[0] = d->vertices[3].position.c[0] = 0;
    d->vertices[0].varying[0].c[0] = 0.1f;
    compare(false);
    d->vertices[0].varying[0].c[0] = 0;
    g->bundles[4].vadd.modifier = 2;
    compare(false);
    g->bundles[4].vadd.modifier = 0;
    g->bundles[3].vmul.a.lane[0] = 2; /* red uses another sample */
    compare(false);
    g->bundles[3].vmul.a.lane[0] = 1;
    g->uniforms[0] = NAN;
    compare(false);
    g->uniforms[0] = 0;
    compare(true);
}

/* Planar and RGBA draws share row storage. Alternate them within
 * one pass and reuse both textures, including their page mappings. */
static void overlays(void)
{
    pass.width = pass.height = 16;
    SX7Draw *movie = planes(1, true), *ui = movie + 1;
    *ui = *movie;
    ui->texture = (SX7Texture){.width = 16, .height = 16, .pitch = 16, .texel_bytes = 4,
        .format = SX7_TEX_RGBA8888, .address = IMAGES + 4096, .tiled = true,
        .nearest = true, .min_nearest = true, .wrap = {SX7_EDGE, SX7_EDGE}};
    for (unsigned i = 0; i < 256; ++i) {
        ram[ui->texture.address / 4 + i] = i * 0x85920173u;
    }
    ui->blend = SX7_OVER;
    ui->program = (SX7FragmentProgram){.varyings = 1};
    for (unsigned k = 0; k < 2; ++k) {
        ui->program.coord[k] = sx7_pp_emit(&ui->program, PP_VARYING, k, 0);
    }
    for (unsigned k = 0; k < 4; ++k) {
        ui->program.color[k] = sx7_pp_emit(&ui->program, PP_TEXTURE, k, 0);
    }
    ui->fragment = sx7_pp_classify(&ui->program);
    raster.draws[2] = *movie;
    raster.draws[2].clip = (SX7Scissor){2, 4, 16, 13};
    raster.draws[3] = *ui;
    raster.draws[3].clip = (SX7Scissor){0, 8, 12, 16};
    raster.count = 4;

    uint32_t expected[256];
    unsigned left = SX7_WORK_LIMIT, budget = SX7_WORK_LIMIT;
    SX7General *g = &raster.general;
    g->budget = SX7_GENERAL_LIMIT;
    for (unsigned i = 0; i < raster.count; i += 2) {
        SX7Draw *d = raster.draws + i;
        assert(sx7_general_draw(&mem, &pass, g, d, raster.pixels, raster.depth));
        assert(sx7_map_mips(&mem, &ui->texture, ROOT, raster.texture_pages, raster.level_pages));
        assert(sx7_triangle(&mem, &pass, &raster, d + 1, 0, &left));
        assert(sx7_triangle(&mem, &pass, &raster, d + 1, 3, &left));
    }
    memcpy(expected, raster.pixels, sizeof(expected));
    unsigned bundles = g->budget;
    g->mapped = 0;
    g->budget = SX7_GENERAL_LIMIT;
    mem.page = read_page;
    assert(sx7_render_sample(&mem, &pass, &raster, clear, &budget));
    assert(raster.counts.rectangles == 4 && raster.counts.general_programs == 4);
    assert(budget == left && g->budget == bundles && !memcmp(expected, pass.pixels, sizeof(expected)));
}

int main(void)
{
    /* The separate raster tests exercise the command walk and writeback. */
    (void)sx7_batch;
    (void)sx7_primitives;
    (void)prepare_tiles;
    (void)clear_tiles;
    pass.directory = ROOT;
    pass.remaining = 1;
    varied();
    bounds();
    fallback();
    overlays();
    return 0;
}
