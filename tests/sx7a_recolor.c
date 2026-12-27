/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Programs whose result depends only on the color that the pixel already has
 * (hardware/lumo-recolor.h). Every picture must be the one that the
 * interpreter draws without the color table, for generated programs, blend
 * modes and triangles, and other programs must not match.
 * sx7a_bundles.h writes each program into a paged test RAM. */
#include "sx7a_bundles.h"

static uint32_t before[256], fast[256], slow[256], depth[256];
static const SX7Pass pass = {.width = 16, .height = 16, .remaining = 1, .directory = ROOT};

/* Read the present color into a register. */
static void fetch(bool color_part, unsigned dest)
{
    unsigned at = pipe(PIPE_TEMP);
    set(now.words, at, 4, 2 + color_part);
    set(now.words, at + 1, 5, 7);
    set(now.words, at + 6, 4, dest);
}

static bool matches(const SX7Draw *d)
{
    return d->fragment == SX7_FS_GENERAL &&
           sx7_recolor_match(d, &raster.general.draws[d->general].program, raster.general.bundles);
}

static void compare(const SX7Draw *d)
{
    SX7General *g = &raster.general;
    memcpy(fast, before, sizeof(fast));
    memcpy(slow, before, sizeof(slow));
    g->budget = SX7_GENERAL_LIMIT;
    assert(matches(d) && sx7_general_draw(&mem, &pass, g, d, fast, depth));
    unsigned spent = SX7_GENERAL_LIMIT - g->budget;
    g->budget = SX7_GENERAL_LIMIT;
    for (unsigned first = 0; first < 6; first += 3) {
        assert(sx7_general_triangle(&mem, &pass, g, d, first, false, slow, depth));
    }
    assert(!memcmp(fast, slow, sizeof(fast)) && spent <= 2 * (SX7_GENERAL_LIMIT - g->budget));
}

/* The correction that a browser draws: color.rgb / max(color.a, 1 / 255). */
static void correction(void)
{
    begin();
    fetch(true, 1);
    end(false);
    vector(true, 15, 1, 0xff, C0, 0, 2, X);
    constant(0, 1 / 255.0f, 0, 0, 0);
    end(false);
    special(0, 8, 8);
    end(false);
    vector(false, 0, 1, SAME, 2, 0, 0, X | Y | Z);
    vector(true, 31, 1, SAME, 0, 0, 0, W);
    end(true);
    SX7Draw *d = scene();
    assert(prepare(d));
    for (unsigned i = 0; i < 256; ++i) {
        before[i] = i << 24 | (i / 2) << 16 | (i / 3) << 8 | i;
    }
    compare(d);
    assert(fast[0] == 0 && fast[255] == 0xff7f55ff && fast[128] == 0x808054ff);
    /* Two colors that share a slot of the table take turns. */
    uint32_t other = 1;
    while (sx7_recolor_slot(other) != sx7_recolor_slot(0xff102030)) {
        ++other;
    }
    for (unsigned i = 0; i < 256; ++i) {
        before[i] = i % 3 ? other : 0xff102030;
    }
    compare(d);
}

static void generated(void)
{
    static const uint8_t mul_ops[] = {0, 8, 16, 17, 31}, add_ops[] = {0, 4, 9, 12, 14, 15, 31};
    static const uint32_t blends[] = {0xfc3b1ad2, 0xf0321892, 0xf03b1ad2, 0xfc321892};
    unsigned discarded = 0, changed = 0;
    srand(488);
    for (unsigned round = 0; round < 2000; ++round) {
        begin();
        fetch(true, rand() % 4);
        end(false);
        for (unsigned i = 0; i < 4; ++i) {
            vector(false, mul_ops[rand() % 5], rand() % 4, rand() & 255, rand() % 4, rand() & 255,
                   rand() % 4, 1 + rand() % 15);
            vector(true, add_ops[rand() % 7], rand() % 4, rand() & 255, C0, rand() & 255,
                   rand() % 4, 1 + rand() % 15);
            constant(0, 0.5f, 0.25f, 1, 0.75f);
            end(false);
            if (i == 1 && rand() % 2) {
                leave(3, 1 + rand() % 6, rand() % 16, rand() % 16);
                end(false);
            }
        }
        vector(true, 31, 0, SAME, 0, 0, 0, XYZW);
        end(true);
        SX7Draw *d = scene();
        ram[STATE / 4 + 2] = blends[rand() % 4];
        assert(prepare(d));
        for (unsigned i = 0; i < 4; ++i) {
            for (unsigned k = 0; k < 2; ++k) {
                d->vertices[i].position.c[k] += rand() % 3 ? 0 : (rand() % 257 - 128) / 16.0f;
            }
        }
        d->clip = (SX7Scissor){rand() % 4, rand() % 4, 12 + rand() % 5, 12 + rand() % 5};
        for (unsigned i = 0; i < 256; ++i) {
            before[i] = (uint32_t)rand() * 2u ^ (uint32_t)rand();
            before[i] = rand() % 4 || !i ? before[i] : before[i - 1];
        }
        compare(d);
        discarded += !memcmp(fast, before, sizeof(fast));
        changed += memcmp(fast, before, sizeof(fast)) != 0;
    }
    assert(discarded && changed > 1000);
}

/* What reads anything else, or needs a depth, keeps the usual way. */
static void declined(void)
{
    for (unsigned i = 0; i < 6; ++i) {
        begin();
        if (i == 2) {
            varying(0, 0, 2, 0, 2, XYZW);
        }
        fetch(i != 1, 1);
        end(false);
        if (i == 3) {
            vector(true, 20, 1, SAME, 1, SAME, 1, XYZW);
            end(false);
        }
        if (i == 4) {
            scalar(true, 21, 4, 5, 6);
            end(false);
        }
        vector(true, 31, 1, SAME, 0, 0, 0, XYZW);
        end(true);
        SX7Draw *d = scene();
        assert(prepare(d) && matches(d) == (i == 0 || i == 5));
        SX7Draw changed = *d;
        changed.color.depth.active = true;
        assert(!matches(&changed));
        changed = *d;
        changed.color.multisample = true;
        assert(!matches(&changed));
        changed = *d;
        changed.color.alpha_coverage = true;
        assert(!matches(&changed));
    }
}

int main(void)
{
    (void)sx7_batch;
    (void)sx7_primitives;
    (void)prepare_tiles;
    (void)clear_tiles;
    correction();
    generated();
    declined();
    return 0;
}
