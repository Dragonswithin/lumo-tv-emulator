/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic Mali-400 command lists as the stock driver writes long ones: a
 * list that continues in another buffer before any of its commands, an
 * indexed draw that leaves out the vertices no index names, and the limits
 * of a vertex job. sx7a_jobs.h builds the jobs. sx7a_primitives.c covers what
 * the draws look like and sx7a_raster.c the batch pairing. */
#include "sx7a_jobs.h"

static const uint32_t black[7] = {[4] = 0x123456, 0x5a, 0xff000000};

/* Two quads that share a draw but not a range. The indices start at 5 and
 * leave out twelve vertices between the quads. */
static void range_draw(uint32_t state)
{
    static const uint16_t quads[] = {5, 6, 7, 5, 7, 8, 21, 22, 23, 21, 23, 24};
    memcpy(ram + INDICES / 4, quads, sizeof(quads));
    command(0x2600, 0x1000010b);
    command(state, 0x80000000 | RESULTS >> 4);
    command(RESULTS, 0x10000100);
    command(0x10001, 0x60000000);
    command(INDICES, 0x10000101);
    command(12u << 24 | 5, 0x200000 | SX7_TRIANGLES << 16);
}

static void range_vertices(void)
{
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        vertex(0, i, 4 * x, 4 * y, 0, 1);
        vertex(0, 16 + i, 8 + 4 * x, 8 + 4 * y, 0, 1);
        vertex(0, 4 + i, NAN, NAN, NAN, NAN);           /* nobody may read these */
    }
    memcpy(ram + INPUTS / 4 + 2, (const uint32_t[]){ATTRIBUTES + 16 * 16, 0x8003}, 8);
    memcpy(ram + OUTPUTS / 4 + 2, (const uint32_t[]){RESULTS + 16 * 16, 0x8020}, 8);
}

/* The driver skips eight or more vertices that no index names. */
static void vertex_ranges(void)
{
    static const unsigned four[] = {4, 4};
    begin(1);
    shade(true);
    range_vertices();
    ram[STATE / 4 + 8] = 0xf807;
    list();
    range_draw(STATE);
    command(0, 0x50000000);
    uint32_t end = here();
    commands = ram + VS / 4;
    job(1, true, 2, four);
    uint32_t gp[] = {VS, here(), PLBU, end, LIST, LIST + 512};
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.count == 2);
    assert(sx7_render(&mem, &pass, &raster, black));
    assert(lit() == 32 && at(3, 3) == 0xffff8000 && at(8, 8) == 0xffff8000 && at(11, 11) == 0xffff8000);
    assert(at(4, 4) == 0xff000000 && at(7, 7) == 0xff000000 && at(12, 12) == 0xff000000);

    /* An index into the gap has no vertex. Only its triangle is lost. */
    ram[INDICES / 4 + 3] = 22u << 16 | 9;
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && sx7_render(&mem, &pass, &raster, black));
    assert(at(3, 3) == 0xffff8000 && at(11, 8) == 0xff000000 && at(8, 11) == 0xffff8000);
    ram[INDICES / 4 + 3] = 22u << 16 | 21;

    /* The first range starts at the lowest index and the others follow it. */
    static const struct {
        unsigned word;
        uint32_t value;
    } wrong[] = {
        {0, RESULTS + 16}, {2, RESULTS}, {2, RESULTS + 48}, {2, RESULTS - 16}, {2, RESULTS + 264}, {3, 0x8003}
    };
    for (unsigned i = 0; i < sizeof(wrong) / sizeof(wrong[0]); ++i) {
        uint32_t *word = ram + OUTPUTS / 4 + wrong[i].word, right = *word;
        *word = wrong[i].value;
        assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_VERTEX);
        *word = right;
    }
    ram[OUTPUTS / 4 + 2] = RESULTS + 64;                /* directly behind the first range */
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_TOPOLOGY);
    ram[OUTPUTS / 4 + 2] = RESULTS + 256;

    /* A culled mesh draws two parts of the index list over one vertex job,
     * without its state or with it repeated. */
    for (unsigned repeat = 0; repeat < 2; ++repeat) {
        list();
        range_draw(STATE);
        commands -= 4;
        command(INDICES, 0x10000101);
        command(6u << 24 | 5, 0x200000 | SX7_TRIANGLES << 16);
        if (repeat) {
            command(STATE, 0x80000000 | RESULTS >> 4);
            command(RESULTS, 0x10000100);
        }
        command(INDICES + 12, 0x10000101);
        command(6u << 24 | 5, 0x200000 | SX7_TRIANGLES << 16);
        command(0, 0x50000000);
        gp[3] = here();
        assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.count == 2);
        assert(sx7_render(&mem, &pass, &raster, black) && lit() == 32 && at(11, 11) == 0xffff8000);
    }
    gp[3] = end;
    list();
    range_draw(STATE);
    command(0, 0x50000000);

    /* Every range repeats the stream counts, and the list has to end. */
    uint32_t *second = ram + VS / 4 + 18;
    for (unsigned i = 0; i < 10; ++i) {
        uint32_t right = second[i];
        second[i] = i == 0 || i == 2 ? 0 : i == 5 ? 1 << 24 : right ^ 0x20000;
        assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_VERTEX);
        second[i] = right;
    }
    /* No range is empty, and all draws of a job share one vertex limit. */
    second[4] = 1;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_VERTEX);
    ram[INPUTS / 4 + 3] = 3;                            /* one place for all vertices */
    for (unsigned left = SX7_VERTEX_LIMIT - 4; left <= SX7_VERTEX_LIMIT - 3; ++left) {
        second[4] = left << 24 | 1;
        second[5] = left >> 8;
        assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) == (left == SX7_VERTEX_LIMIT - 4));
    }
    ram[INPUTS / 4 + 3] = 0x8003;
    second[4] = 4u << 24 | 1;
    second[5] = 0;
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));

    /* An array draw has one range, which its semaphore ends. */
    begin(1);
    shade(true);
    range_vertices();
    ram[STATE / 4 + 8] = 0xf007;
    for (unsigned ranges = 2; ranges; --ranges) {
        list();
        command(0x10002, 0x60000000);
        command(0x3200, 0x1000010b);
        command(STATE, 0x80000000 | RESULTS >> 4);
        command(bits(1), 0x1000010d);
        command((ranges * 4) << 24, SX7_POINTS << 16);
        command(0x10001, 0x60000000);
        command(0, 0x50000000);
        gp[3] = here();
        commands = ram + VS / 4;
        job(1, false, ranges, four);
        gp[1] = here();
        assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) == (ranges == 1));
    }
    commands[-1] = 0x60000000;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_VERTEX);
}

/* The setup words of a vertex job, and more streams than the model holds. */
static void vertex_setup(void)
{
    begin(1);
    shade(true);
    vertex(0, 0, 8, 8, 0, 1);
    assert(arrays(SX7_POINTS, 1, 1, 4) && lit() == 16);
    uint32_t end = (PLBU + 8 * (9 + 9 + 1)), *setup = ram + VS / 4 + 4;
    uint32_t gp[] = {VS, VS + 8 * 12, PLBU, end, LIST, LIST + 512};
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    static const unsigned words[] = {1, 3, 5, 6, 7, 8, 9};
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        setup[words[i]] ^= 2;
        assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_VERTEX);
        setup[words[i]] ^= 2;
    }
    /* Each stream is valid on its own. Only their number is too high. */
    for (unsigned i = 0; i < 256; ++i) {
        memcpy(ram + MANY / 4 + 2 * i, ram + INPUTS / 4, 8);
        memcpy(ram + MANY / 4 + 512 + 2 * i, (const uint32_t[]){RESULTS, i ? 0x2021 : 0x8020}, 8);
    }
    setup[10] = MANY;
    setup[12] = MANY + 2048;
    static const unsigned streams[][2] = {
        {1, 1}, {16, 1}, {17, 1}, {256, 1}, {1, SX7_VARYINGS + 2}, {1, SX7_VARYINGS + 3}, {1, 256}
    };
    for (unsigned i = 0; i < sizeof(streams) / sizeof(streams[0]); ++i) {
        unsigned in = streams[i][0], out = streams[i][1];
        setup[6] = (in - 1) << 24 | (out - 1) << 8;
        setup[11] = 0x20000000 | in << 17;
        setup[13] = 0x20000008 | out << 17;
        assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) == (in <= 16 && out <= SX7_VARYINGS + 2));
    }
}

/* The driver never writes more than 256 ranges. */
static void range_limit(void)
{
    enum { PLACES = MANY + 12288 };
    static unsigned one[SX7_RANGE_LIMIT + 1];
    begin(1);
    shade(true);
    ram[STATE / 4 + 8] = 0xf807;
    for (unsigned i = 0; i <= SX7_RANGE_LIMIT; ++i) {
        one[i] = 1;
        ram[PLACES / 4 + 2 * i] = RESULTS + 16 * 9 * i;
        ram[PLACES / 4 + 2 * i + 1] = 0x8020;
    }
    memcpy(ram + INDICES / 4, (const uint16_t[]){0, 9 * 7, 9 * 255}, 6);
    for (unsigned ranges = SX7_RANGE_LIMIT; ranges <= SX7_RANGE_LIMIT + 1; ++ranges) {
        list();
        command(0x2600, 0x1000010b);
        command(STATE, 0x80000000 | RESULTS >> 4);
        command(RESULTS, 0x10000100);
        command(INDICES, 0x10000101);
        command(3u << 24, 0x200000 | SX7_TRIANGLES << 16);
        command(0, 0x50000000);
        uint32_t end = here();
        commands = ram + MANY / 4;
        job(1, true, ranges, one);
        for (unsigned i = 0; i < ranges; ++i) {
            ram[MANY / 4 + 10 + 8 * i] = INPUTS;
            ram[MANY / 4 + 12 + 8 * i] = PLACES + 8 * i;
        }
        uint32_t gp[] = {MANY, here(), PLBU, end, LIST, LIST + 512};
        assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) == (ranges == SX7_RANGE_LIMIT));
        assert(raster.stage == (ranges == SX7_RANGE_LIMIT ? SX7_STAGE_COMMAND : SX7_STAGE_VERTEX));
    }
}

/* Move a list to another buffer and go on in a third one before command
 * "at", as the driver does when a buffer is full. Returns the end. */
static uint32_t split(uint32_t from, unsigned count, uint32_t to, uint32_t rest, unsigned at)
{
    memset(ram + to / 4, 0xff, 8 * count + 8);
    memset(ram + rest / 4, 0xff, 8 * count + 8);
    memcpy(ram + to / 4, ram + from / 4, 8 * at);
    memcpy(ram + to / 4 + 2 * at, (const uint32_t[]){rest, 0xf0000000}, 8);
    memcpy(ram + rest / 4, ram + from / 4 + 2 * at, 8 * (count - at));
    return rest + 8 * (count - at);
}

/* Three draws in one job. A new buffer can start before any command of
 * either list, inside a draw too, and can lie below the first one. */
static void chained_lists(void)
{
    enum { LONG = MANY, HIGH = MANY + 4096, LOW = MANY + 2048, TOP = MANY + 8192, SETUP = 9 };
    static SX7Draw want[4];
    static const unsigned four[] = {4, 4}, one = 1;
    begin(1);
    shade(true);
    range_vertices();
    memcpy(ram + STATE / 4 + 16, ram + STATE / 4, 64);
    ram[STATE / 4 + 8] = 0xf007;                        /* points */
    ram[STATE / 4 + 16 + 8] = 0xf807;                   /* triangles */
    list();
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 1) {
            range_draw(STATE + 64);
            continue;
        }
        command(0x10002, 0x60000000);
        command(0x3200, 0x1000010b);
        command(STATE, 0x80000000 | RESULTS >> 4);
        command(bits(i ? 2 : 6), 0x1000010d);
        command(1 << 24, SX7_POINTS << 16);
        command(0x10001, 0x60000000);
    }
    command(0, 0x50000000);
    uint32_t end = here();
    commands = ram + LONG / 4;
    job(1, false, 1, &one);
    job(1, true, 2, four);
    job(1, false, 1, &one);
    uint32_t last = here();
    unsigned vertex_commands = (last - LONG) / 8, plbu_commands = (end - PLBU) / 8;
    uint32_t gp[] = {LONG, last, PLBU, end, LIST, LIST + 512};
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.count == 4);
    memcpy(want, raster.draws, sizeof(want));

    for (unsigned down = 0; down < 2; ++down) {
        uint32_t to = down ? HIGH : LOW, rest = down ? LOW : HIGH;
        gp[2] = PLBU;
        gp[3] = end;
        for (unsigned i = 0; i < vertex_commands; ++i) {
            gp[0] = to;
            gp[1] = split(LONG, vertex_commands, to, rest, i);
            memset(raster.draws, 0, sizeof(want));
            assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.count == 4);
            assert(!memcmp(want, raster.draws, sizeof(want)));
        }
        gp[0] = LONG;
        gp[1] = last;
        for (unsigned i = SETUP; i < plbu_commands; ++i) {
            gp[2] = to;
            gp[3] = split(PLBU, plbu_commands, to, rest, i);
            memset(raster.draws, 0, sizeof(want));
            assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.count == 4);
            assert(!memcmp(want, raster.draws, sizeof(want)));
        }
    }

    /* A buffer can be as short as one command. */
    memset(ram + HIGH / 4, 0xff, 4096);
    for (unsigned i = 0; i < vertex_commands; ++i) {
        memcpy(ram + HIGH / 4 + 4 * i, ram + LONG / 4 + 2 * i, 8);
        ram[HIGH / 4 + 4 * i + 2] = HIGH + 16 * (i + 1);
        ram[HIGH / 4 + 4 * i + 3] = 0xf0000000;
    }
    gp[0] = HIGH;
    gp[1] = HIGH + 16 * vertex_commands - 8;
    gp[2] = PLBU;
    gp[3] = end;
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp) && !memcmp(want, raster.draws, sizeof(want)));
    gp[1] -= 16;                                        /* the last command is missing */
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_VERTEX);
    gp[0] = LONG;
    gp[1] = last;

    /* A jump needs a target that has commands and is not another jump. */
    uint32_t *jump = ram + HIGH / 4 + 2 * (SETUP + 1);
    gp[2] = HIGH;
    gp[3] = split(PLBU, plbu_commands, HIGH, LOW, SETUP + 1);
    const uint32_t targets[] = {0, LOW + 4, HIGH + 8 * (SETUP + 1), TOP};
    memcpy(ram + TOP / 4, (const uint32_t[]){LOW, 0xf0000000}, 8);
    for (unsigned i = 0; i < 4; ++i) {
        *jump = targets[i];
        assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_COMMAND);
    }
    *jump = LOW;
    assert(sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    /* The list ends at its end address and nowhere before it. */
    memcpy(ram + gp[3] / 4 - 2, (const uint32_t[]){0, 0x50000000, 0, 0x50000000}, 16);
    gp[3] += 8;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_COMMAND);
    gp[3] -= 8;
    gp[1] += 8;                                         /* a vertex command that no draw uses */
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp));
    gp[1] -= 8;
    /* A list that comes back to itself ends in an error, not in a hang. */
    ram[HIGH / 4 + 2 * SETUP] = 0;
    ram[HIGH / 4 + 2 * SETUP + 1] = 0x1000010a;
    *jump = HIGH + 8 * SETUP;
    assert(!sx7_primitives(&mem, &pass, &raster, ROOT, gp) && raster.stage == SX7_STAGE_COMMAND);
}

int main(void)
{
    (void)sx7_batch;
    (void)prepare_tiles;
    (void)clear_tiles;
    vertex_ranges();
    vertex_setup();
    range_limit();
    chained_lists();
    return 0;
}
