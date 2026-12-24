/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Passes whose samples differ: coverage per sample, the sample mask, alpha
 * to coverage, and how the write-back unit stores four images, their mean,
 * or the mean of 16 samples in an image of half the size
 * (hardware/lumo-multisample.h, hardware/lumo-writeback.h). The jobs come
 * from sx7a_jobs.h. */
#include "sx7a_jobs.h"

enum { STREAM = UNIFORMS + 512, OUTPUT = MANY };

static bool write_span(void *opaque, uint32_t p, const uint32_t *src, unsigned count)
{
    assert(opaque == ram && p >= OUTPUT && p + 4 * count <= sizeof(ram));
    memcpy(ram + p / 4, src, 4 * count);
    return true;
}

static bool write_word(void *opaque, uint32_t p, uint32_t value, unsigned count)
{
    return count == 1 && write_span(opaque, p, &value, 1);
}

/* A quad over columns 0 to 4.5. Two samples of column 4 lie left of its edge. */
static bool half_column(uint32_t coverage)
{
    ram[STATE / 4 + 8] = coverage;
    for (unsigned i = 0; i < 4; ++i) {
        vertex(0, i, i == 1 || i == 2 ? 4.5f : 0, i >= 2 ? 16 : 0, 0, 1);
    }
    return arrays(SX7_TRIANGLE_FAN, 4, 1, 0);
}

static bool store(uint32_t samples, uint32_t distance, uint32_t scale)
{
    static const uint32_t end[] = {0, 0xb8000000, 0xe0000002 | LIST >> 3, 0xb0000000, 0, 0xbc000000};
    memcpy(ram + STREAM / 4, end, sizeof(end));
    uint32_t pp[256] = {[0] = STREAM, [4] = 0x123456, [5] = 0x5a, [6] = 0xff000000, 0xff000000, 0xff000000,
                        0xff000000, [64] = 2, OUTPUT, 3, scale, 0, 8, 0, samples, distance};
    return clear_tiles(&mem, &pass, ROOT, pp);
}

int main(void)
{
    (void)sx7_batch;
    (void)prepare_tiles;
    mem.span = write_span;
    mem.store = write_word;
    begin(1);
    shade(true);
    assert(half_column(0xf06f) && lit() == 5 * 16 && at(3, 7) == 0xffff8000 && at(4, 7) == 0xff804000);
    assert(store(15, 1024, 0));
    for (unsigned k = 0; k < 4; ++k) {
        assert(ram[OUTPUT / 4 + 256 * k + 16 * 7 + 4] == (k & 1 ? 0xff000000 : 0xffff8000));
    }
    assert(half_column(0xf06f) && store(0, 0, 0) && ram[OUTPUT / 4 + 16 * 7 + 4] == 0xff804000);
    /* Sixteen samples: columns 4 and 5 become one pixel, a quarter covered. */
    assert(half_column(0xf06f) && store(0, 0, WB_HALF));
    assert(ram[OUTPUT / 4 + 16 * 3 + 1] == 0xffff8000 && ram[OUTPUT / 4 + 16 * 3 + 2] == 0xff402000 &&
           ram[OUTPUT / 4 + 16 * 3 + 3] == 0xff000000);
    /* One sample of whole pixels, as in the reload of a saved image. */
    assert(half_column(0x1007) && at(3, 7) == 0xff402000 && at(4, 7) == 0xff000000);
    /* Half an alpha fills two samples, which keep it in the image. */
    ram[CONSTANTS / 4 + 1] = 0x38000000;
    assert(half_column(0xf0ef) && at(3, 7) == 0xc0804000);
    return 0;
}
