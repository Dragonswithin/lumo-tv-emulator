/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A frame in two geometry jobs, as the stock driver writes one when a page
 * reads what it has drawn before the frame is done. The first job saves the
 * registers of its primitive list, and the second one loads them and adds to
 * the same tile lists (hardware/lumo-commands.h, hardware/lumo-tiles.h). The
 * jobs come from sx7a_jobs.h. The order of the commands follows a list that
 * the stock driver wrote in an emulated M60-D1. */
#include "sx7a_jobs.h"

enum { SAVED = MANY, OTHER_LISTS = MANY + 1024, OTHER = MANY + 2048, HEAP = LIST };

static const uint32_t black[7] = {[4] = 0x123456, 0x5a, 0xff000000};
static const uint8_t order[] = {3, 4, 7, 8, 5, 6};
static SX7Batch queue[SX7_PENDING];

static bool write_word(void *opaque, uint32_t p, uint32_t value, unsigned count)
{
    assert(opaque == ram && !(p & 3) && p < sizeof(ram) && count == 4);
    ram[p / 4] = value;
    return true;
}

/* The start of a job that goes on with a frame. */
static void resume(void)
{
    list();
    uint32_t viewport[8];
    commands -= 8;
    memcpy(viewport, commands, sizeof(viewport));
    command(SAVED, SX7_LIST_LOAD + 3);
    command(SAVED + 4, SX7_LIST_LOAD + 4);
    memcpy(commands, viewport, sizeof(viewport));
    commands += 8;
    for (unsigned i = 2; i < 6; ++i) {
        command(SAVED + 4 * i, SX7_LIST_LOAD + order[i]);
    }
}

/* One quad, eight pixels wide, from column `left`. */
static void quad(unsigned left)
{
    for (unsigned i = 0; i < 4; ++i) {
        vertex(0, i, left + (i == 1 || i == 2 ? 8 : 0), i >= 2 ? 16 : 0, 0, 1);
    }
    command(0x10002, 0x60000000);
    command(0x2200, 0x1000010b);
    command(STATE, 0x80000000 | RESULTS >> 4);
    command(4 << 24, SX7_TRIANGLE_FAN << 16);
    command(0x10001, 0x60000000);
}

static void save(void)
{
    for (unsigned i = 0; i < 6; ++i) {
        command(SAVED + 4 * i, SX7_LIST_SAVE + order[i]);
    }
    command(0, 0xd0000000);
}

static void close_job(uint32_t gp[static 6], unsigned draws)
{
    static const unsigned four = 4;
    command(0, 0x50000000);
    uint32_t end = here();
    commands = ram + VS / 4;
    if (draws) {
        job(1, false, 1, &four);
    }
    const uint32_t words[] = {VS, here(), PLBU, end, HEAP, HEAP + 512};
    memcpy(gp, words, sizeof(words));
}

static SX7Batch *start(const uint32_t *gp)
{
    return sx7_batch(&mem, queue, ROOT, gp, false);
}

static bool walk(SX7Batch *batch, const uint32_t *gp)
{
    return sx7_primitives(&mem, &batch->pass, &batch->raster, ROOT, gp);
}

static bool draw(SX7Batch *batch)
{
    bool drawn = sx7_render(&mem, &batch->pass, &batch->raster, black);
    pass = batch->pass;                 /* for lit() and at() */
    batch->pass.remaining = 0;          /* as after the last pixel job */
    return drawn;
}

static void frame(void)
{
    uint32_t gp[6], other[6];
    memset(ram + SAVED / 4, 0xff, 64);
    list();
    quad(0);
    save();
    close_job(gp, 1);
    SX7Batch *batch = start(gp);
    assert(batch == queue && walk(batch, gp) && batch->raster.count == 1 && batch->raster.held);
    const uint32_t saved[] = {HEAP, HEAP + 512, 0, bits(16), 0, bits(16)};
    assert(!memcmp(ram + SAVED / 4, saved, sizeof(saved)) && ram[SAVED / 4 + 6] == ~0u);
    assert(draw(batch) && lit() == 128 && at(7, 9) == 0xffff8000 && at(8, 9) == 0xff000000);

    /* What the page does with the picture so far needs a place of its own. */
    for (unsigned i = 0; i < 16; ++i) {
        ram[OTHER_LISTS / 4 + i] = OTHER + 32 * i;
    }
    list();
    ram[PLBU / 4 + 8] = OTHER_LISTS;
    quad(4);
    close_job(other, 1);
    batch = start(other);
    assert(batch == queue + 1 && walk(batch, other) && !batch->raster.held);
    assert(draw(batch) && lit() == 128 && at(4, 0) == 0xffff8000);
    batch = start(other);
    assert(batch == queue + 1);

    /* The second job adds a quad. Its pixel jobs draw both of them. */
    resume();
    quad(8);
    close_job(gp, 1);
    batch = start(gp);
    assert(batch == queue && walk(batch, gp) && !batch->raster.held);
    assert(batch->raster.count == 2 && batch->raster.earlier == 1 && batch->pass.remaining == 1);
    assert(draw(batch) && lit() == 256 && at(0, 0) == 0xffff8000 && at(15, 15) == 0xffff8000);
    /* The frame is complete, so nothing can go on with it. */
    assert(!start(gp) && sx7_batch_room(queue));
}

/* A frame can be split more than once, and before its first draw. */
static void parts(void)
{
    uint32_t gp[6];
    for (unsigned part = 0; part < 4; ++part) {
        if (part) {
            resume();
            quad(part == 1 ? 0 : 8);
        } else {
            list();
        }
        if (part < 3) {
            save();
        }
        close_job(gp, part);
        SX7Batch *batch = start(gp);
        assert(batch == queue && walk(batch, gp));
        assert(batch->raster.count == part && batch->raster.held == (part < 3));
        if (part) {
            assert(draw(batch) && lit() == (part == 1 ? 128 : 256));
        }
    }
}

/* A new frame over the same tile lists drops what was held. */
static void given_up(void)
{
    uint32_t gp[6];
    for (unsigned i = 0; i < 2; ++i) {
        list();
        quad(8 * i);
        save();
        close_job(gp, 1);
        assert(start(gp) == queue && walk(queue, gp) && queue->raster.count == 1 && draw(queue));
        assert(lit() == 128 && at(8 * i, 0) == 0xffff8000);
    }
    /* Held frames take places too, until the oldest is given up. */
    for (unsigned i = 0; i < SX7_PENDING; ++i) {
        assert(sx7_batch_room(queue));
        queue[i].raster.held = true;
        queue[i].order = i + 1;
    }
    assert(!sx7_batch_room(queue));
    sx7_batch_forget(queue);
    assert(sx7_batch_room(queue) && !queue[0].raster.held && queue[1].raster.held);
    resume();
    quad(0);
    close_job(gp, 1);
    assert(!start(gp));
}

static void malformed(void)
{
    uint32_t gp[6];
    memset(queue, 0, SX7_PENDING * sizeof(*queue));
    static const uint32_t places[] = {SAVED + 2, 0x100000};
    for (unsigned i = 0; i < 2; ++i) {
        list();
        quad(0);
        command(places[i], SX7_LIST_SAVE + 3);
        close_job(gp, 1);
        assert(!walk(queue, gp) && !queue->raster.held);
        resume();
        ram[PLBU / 4 + 12] = places[i];
        quad(0);
        close_job(gp, 1);
        assert(!walk(queue, gp));
    }
    resume();
    ram[PLBU / 4 + 13] = SX7_LIST_LOAD + 5;
    quad(0);
    close_job(gp, 1);
    assert(!walk(queue, gp));
    /* Not every page that a job can read may be written. */
    list();
    quad(0);
    save();
    close_job(gp, 1);
    ram[TABLE / 4 + SAVED / 4096] &= ~4u;
    assert(!walk(queue, gp));
    ram[TABLE / 4 + SAVED / 4096] |= 4;
    assert(walk(queue, gp));
}

int main(void)
{
    (void)arrays;
    (void)prepare_tiles;
    (void)clear_tiles;
    mem.store = write_word;
    begin(1);
    shade(true);
    ram[STATE / 4 + 8] = 0xf807;                        /* triangles */
    frame();
    parts();
    given_up();
    malformed();
    return 0;
}
