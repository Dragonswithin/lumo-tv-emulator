/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Drive the SX7A mixer's interrupt pins with synthetic register writes.
 * In particular a vblank can land between two guest clear strobes. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint8_t registers[128], video[128];
    unsigned irq[160];
    int64_t vblank;
} SX7;

static unsigned edges;
static int64_t now;
static unsigned time_reads;
enum { QEMU_CLOCK_VIRTUAL };

static int64_t qemu_clock_get_ns(unsigned clock)
{
    assert(clock == QEMU_CLOCK_VIRTUAL);
    time_reads++;
    return now;
}

static void qemu_irq_pulse(unsigned line)
{
    assert(line == 116);
    edges++;
}

#include "../hardware/lumo-clock.h"

static uint32_t sx7_get(uint8_t *regs, uint32_t address, unsigned size)
{
    uint32_t word = 0;
    assert((size == 1 || size == 4) && (address & 127) <= 124);
    memcpy(&word, regs + (address & 127), size);
    return word;
}

static void sx7_put(uint8_t *regs, uint32_t address, unsigned size, uint32_t word)
{
    assert((size == 1 || size == 4) && (address & 127) <= 124);
    memcpy(regs + (address & 127), &word, size);
}

#include "../hardware/lumo-blend.h"

static void control(SX7 *s, uint32_t value)
{
    blend_write(s, BLEND_MASK, value);
    sx7_put(s->registers, BLEND_MASK, 4, value);
}

int main(void)
{
    SX7 s = {0};
    s.irq[116 - 32] = 116;
    uint8_t *r = s.registers;
    control(&s, 0xc00);
    blend_tick(&s, 0);
    assert(!edges);
    assert(!sx7_get(s.video, BLEND_BOUNDARIES, 4));
    sx7_put(r, TIMING_BASE + 0x34, 4, 2200);
    sx7_put(r, TIMING_BASE + 0x38, 4, 1125);
    sx7_put(r, TIMING_BASE + 0x3c, 4, 1920);
    sx7_put(r, TIMING_BASE + 0x40, 4, 1080);
    blend_tick(&s, 16666667);
    blend_tick(&s, 33333333);
    assert(edges == 1 && sx7_get(r, BLEND_STATUS, 1) == 12);

    /* Acknowledge source 3, then a new frame arrives before source 2. */
    control(&s, 0x80c00);
    control(&s, 0xc00);
    assert(sx7_get(r, BLEND_STATUS, 1) == 4);
    blend_tick(&s, 33333334);
    control(&s, 0x40c00);
    control(&s, 0xc00);
    assert(edges == 2 && sx7_get(r, BLEND_STATUS, 1) == 8);
    blend_tick(&s, 50000000);
    assert(edges == 3 && sx7_get(r, BLEND_STATUS, 1) == 12);
    assert(sx7_get(s.video, BLEND_BOUNDARIES, 4) == 3);
    assert(sx7_get(s.video, BLEND_PULSES, 4) == 3);
    assert(sx7_get(s.video, BLEND_PENDING, 4) == 2);
    for (unsigned i = 0; i < 8; ++i) {
        bool active = i == 2 || i == 3;
        assert(sx7_get(s.video, BLEND_SOURCES + 4 * i, 4) == (active ? 3u : 0u));
        assert(sx7_get(s.video, BLEND_CLEARS + 4 * i, 4) == (active ? 1u : 0u));
    }

    /* A held clear and a masked mixer cannot generate new interrupts. */
    control(&s, 0xc0c00);
    blend_tick(&s, 66666667);
    assert(edges == 3 && !sx7_get(r, BLEND_STATUS, 1));
    control(&s, 0);
    blend_tick(&s, 83333334);
    assert(edges == 3 && !sx7_get(r, BLEND_STATUS, 1));
    control(&s, 0x800);
    assert(sx7_get(s.video, BLEND_BOUNDARIES, 4) == 5);
    assert(sx7_get(s.video, BLEND_PULSES, 4) == 3);
    assert(sx7_get(s.video, BLEND_CLEARS + 12, 4) == 2);
    blend_tick(&s, 100000000);
    assert(edges == 4 && sx7_get(r, BLEND_STATUS, 1) == 8);
    blend_tick(&s, 500125000);
    assert(edges == 5 && s.vblank == 516666667);
    assert(sx7_get(s.video, BLEND_SKIPPED, 4) == 23);
    blend_tick(&s, 516666666);
    assert(edges == 5);

    /* A late timer must not reorder a frame edge after an MMIO access.
     * Exercise the status, both plane banks and a timing change. */
    now = 524000000;
    sx7a_mixer_access(&s, 0xf5027004);
    assert(!time_reads && edges == 5);
    sx7a_mixer_access(&s, 0xf9500020);
    assert(time_reads == 1 && edges == 6 && s.vblank == 533333334);
    sx7a_mixer_access(&s, BLEND_STATUS);
    blend_tick(&s, now);
    assert(edges == 6);
    now = 533333334;
    sx7a_mixer_access(&s, 0xf9540858);
    assert(edges == 7);
    now = 550000000;
    sx7a_mixer_access(&s, BLEND_MASK);
    control(&s, 0);
    assert(edges == 8);
    now = 566666667;
    sx7a_mixer_access(&s, TIMING_BASE + 0x40);
    assert(edges == 8 && s.vblank == 583333334);
    assert(sx7_get(s.video, BLEND_TIME_MS, 4) == 566);
    assert(sx7_get(s.video, BLEND_PULSES, 4) == edges);
    assert(sx7_get(s.video, BLEND_SOURCES + 8, 4) == 3);
    assert(sx7_get(s.video, BLEND_SOURCES + 12, 4) == 8);
    assert(sx7_get(s.video, BLEND_MMIO, 4) == 4);
    assert(sx7_get(s.video, BLEND_SKIPPED, 4) == 23);
    /* Byte enables must not replay a clear strobe from another lane. */
    sx7_put(r, BLEND_STATUS, 1, 0x0c);
    blend_write(&s, BLEND_MASK + 1, 0xff);
    blend_write(&s, BLEND_MASK + 3, 0xff);
    blend_write(&s, BLEND_MASK + 6, 0x0c);
    assert(sx7_get(r, BLEND_STATUS, 1) == 0x0c);
    blend_write(&s, BLEND_MASK + 2, 8);
    assert(sx7_get(r, BLEND_STATUS, 1) == 4);
    blend_write(&s, BLEND_MASK + 2, 0xff04);
    assert(!sx7_get(r, BLEND_STATUS, 1));
    assert(sx7_get(s.video, BLEND_CLEARS + 8, 4) == 3);
    assert(sx7_get(s.video, BLEND_CLEARS + 12, 4) == 3);
    return 0;
}
