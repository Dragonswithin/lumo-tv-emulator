/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the flip and IRQ paths together, with and without panel timing.
 * Synthetic register banks keep the converter, overlay and mixer apart.
 * tools/check-models.sh builds it for the SX7B board (LUMO_SX7B_DRAW) and
 * for the M60-D1 board (adding LUMO_SX7A_488). */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../hardware/lumo-clock.h"

typedef struct {
    uint8_t registers[4 * 4096], video[0x7000];
    int64_t vblank;
    unsigned irq[160];
    struct { struct TestLink { uint64_t clock_ticks; } *link; } controller;
} SX7;
static SX7 chip;
static unsigned edges;

static uint8_t *cell(uint8_t *bank, uint32_t addr, unsigned size)
{
    assert((size == 4 || size == 1) && !(addr % size));
    if (bank == chip.video) {
        assert(addr <= sizeof(chip.video) - size);
        return bank + addr;
    }
    assert(bank == chip.registers);
    switch (addr >> 12) {
    case 0xf9080: return bank + (addr & 4095);
    case 0xf9500: return bank + 4096 + (addr & 4095);
    case 0xf9540: return bank + 8192 + (addr & 4095);
    case 0xf9541: return bank + 12288 + (addr & 4095);
    default: assert(0);
    }
}

static uint32_t sx7_get(uint8_t *bank, uint32_t addr, unsigned size)
{
    uint32_t value = 0;
    memcpy(&value, cell(bank, addr, size), size);
    return value;
}

static void sx7_put(uint8_t *bank, uint32_t addr, unsigned size, uint32_t value)
{
    memcpy(cell(bank, addr, size), &value, size);
}

#ifdef LUMO_SX7B_DRAW
static bool sx7_panel_flags(uint8_t *bank)
{
    assert(bank == chip.registers);
    return false;
}
#endif

#ifdef LUMO_SX7A_488
#include "../hardware/lumo-gates.h"

static void gate_write(unsigned writer, uint32_t reg, unsigned size, uint32_t value)
{
    sx7a_overlay_write(chip.video, chip.registers, writer, reg, size, value);
    sx7_put(chip.registers, reg | 0xf0000000u, size, value);
}

enum { QEMU_CLOCK_VIRTUAL };
static int64_t qemu_clock_get_ns(unsigned clk)
{
    assert(clk == QEMU_CLOCK_VIRTUAL);
    return chip.vblank;
}

static void qemu_irq_pulse(unsigned irq)
{
    assert(irq == 116);
    edges++;
}
#else
static bool high;
static void qemu_set_irq(unsigned irq, bool level)
{
    assert(irq == 116);
    edges += level && !high;
    high = level;
}
#endif

#include "../hardware/lumo-blend.h"

#ifdef LUMO_SX7A_488
static void first(unsigned event, unsigned phase, uint64_t ns, uint64_t ticks)
{
    uint32_t at = SX7A_STARTUP_AT(event);
    assert(sx7_get(chip.video, at, 4) == SX7A_STARTUP_V1);
    assert(sx7_get(chip.video, at + 4, 4) == phase);
    assert(sx7_get(chip.video, at + 8, 4) == (uint32_t)ns);
    assert(sx7_get(chip.video, at + 12, 4) == ns >> 32);
    assert(sx7_get(chip.video, at + 16, 4) == (uint32_t)ticks);
    assert(sx7_get(chip.video, at + 20, 4) == ticks >> 32);
}

static void startup(void)
{
    uint8_t *v = chip.video;
    uint32_t mode = SX7A_SOURCE_ON | 16u; /* 1080p60 */
    uint32_t main = 4u << 16 | mode, aux = 5u << 16 | mode;
    uint64_t ns = 42500123456ull, ticks = 5980123456ull;
    struct TestLink link = { ticks };
    chip.controller.link = &link;
    memset(v, 0, sizeof(chip.video));
    sx7_put(v, 0, 4, 5);
    sx7_put(v, 4, 4, 7); /* logo */
    sx7a_startup_frame(&chip, 0, 8);
    first(SX7A_FIRST_PRIMARY, 0, 0, ticks);
    assert(!sx7_get(v, SX7A_STARTUP_AT(SX7A_FIRST_OVERLAY), 4));

    /* A stale lock, a different selected mode and an invalid port must
     * never claim the first observation. HDMI 5 has no port prefix. */
    sx7_put(v, SX7A_SOURCE(3), 4, mode);
    sx7_put(v, SX7A_SOURCE(4), 4, mode + 1);
    sx7_put(v, SX7A_RX_CLOCK, 4, main);
    sx7_put(v, SX7A_HDMI5_CLOCK, 4, mode);
    sx7_put(v, SX7A_CABLES, 4, 16);
    sx7a_startup_frame(&chip, ns - 2, 12);
    sx7_put(v, SX7A_CABLES, 4, 24);
    sx7_put(v, SX7A_RX_CLOCK, 4, aux);
    sx7_put(v, SX7A_HDMI5_CLOCK, 4, aux);
    sx7a_startup_frame(&chip, ns - 1, 12);
    for (unsigned i = SX7A_FIRST_LOCK; i < SX7A_FIRST_COUNT; ++i) {
        assert(!sx7_get(v, SX7A_STARTUP_AT(i), 4));
    }

    sx7_put(v, SX7A_GIC_MIXER + 4 * MIX_DISABLES, 4, 1);
    sx7_put(v, 4, 4, 9); /* full page */
    sx7_put(v, SX7A_RX_CLOCK, 4, main);
    sx7_put(v, SX7A_RX_READ, 4, main);
    sx7_put(v, SX7A_SOURCE(4), 4, mode);
    sx7_put(v, SX7A_HDMI5_CLOCK, 4, mode);
    sx7_put(v, SX7A_HDMI5_READ, 4, mode + 1);
    sx7_put(v, SX7A_FRC_SOURCE, 4, 6);
    sx7_put(v, SX7A_FRC_ACTIVE, 4, main);
    sx7a_startup_frame(&chip, ns, 12);
    first(SX7A_FIRST_OVERLAY, 1, ns, ticks);
    first(SX7A_FIRST_LOCK + 3, 1, ns, ticks);
    first(SX7A_FIRST_READ + 3, 1, ns, ticks);
    first(SX7A_FIRST_LOCK + 4, 1, ns, ticks);
    assert(!sx7_get(v, SX7A_STARTUP_AT(SX7A_FIRST_READ + 4), 4));
    assert(!sx7_get(v, SX7A_STARTUP_AT(SX7A_FIRST_ROUTE + 3), 4));
    assert(!sx7_get(v, BLEND_FIRST_MS, 4) && sx7_get(v, BLEND_FIRST_MASK, 4) == 8);

    link.clock_ticks++;
    sx7_put(v, SX7A_GIC_MIXER + 4 * MIX_ENABLED, 4, 1);
    sx7_put(v, SX7A_HDMI5_READ, 4, mode);
    sx7_put(v, SX7A_FRC_ACTIVE, 4, aux);
    sx7a_startup_frame(&chip, ns + 1, 12);
    first(SX7A_FIRST_READ + 4, 2, ns + 1, ticks + 1);
    first(SX7A_FIRST_ROUTE + 4, 2, ns + 1, ticks + 1);
    sx7_put(v, SX7A_GIC_MIXER + 4 * MIX_DISABLES, 4, 2);
    sx7_put(v, SX7A_GIC_MIXER + 4 * MIX_ENABLED, 4, 0);
    sx7_put(v, SX7A_FRC_SOURCE, 4, 5);
    sx7_put(v, SX7A_FRC_ACTIVE, 4, main);
    sx7a_startup_frame(&chip, ns + 2, 12);
    first(SX7A_FIRST_ROUTE + 3, 2, ns + 2, ticks + 1);
    first(SX7A_FIRST_LOCK + 4, 1, ns, ticks);
    first(SX7A_FIRST_PRIMARY, 0, 0, ticks);

    /* The TV can publish a sink profile before any source is connected.
     * HDMI 1 is channel 2. A valid bit and an enable on different
     * channels are insufficient, as is a converter write alone. */
    sx7_put(v, SX7A_CABLES, 4, 0);
    sx7_put(v, SX7A_DDC_LINES, 4, 0x410);
    sx7_put(v, SX7A_HDMI5_DISPLAY, 4, 1);
    sx7a_startup_frame(&chip, ns + 3, 12);
    for (unsigned i = 0; i < 5; ++i) {
        assert(!sx7_get(v, SX7A_STARTUP_AT(SX7A_FIRST_EDID + i), 4));
    }
    unsigned channels[] = {2, 0, 1, 3};
    for (unsigned i = 0; i < 4; ++i) {
        sx7_put(v, SX7A_DDC_LINES, 4, 0x110u << channels[i]);
        sx7a_startup_frame(&chip, ns + 4 + i, 12);
        first(SX7A_FIRST_EDID + i, 2, ns + 4 + i, ticks + 1);
    }
    sx7_put(v, SX7A_DDC_LINES, 4, 0xfff);
    sx7_put(v, SX7A_HDMI5_DISPLAY, 4, 3);
    sx7a_startup_frame(&chip, ns + 8, 12);
    first(SX7A_FIRST_EDID + 4, 2, ns + 8, ticks + 1);
    first(SX7A_FIRST_EDID, 2, ns + 4, ticks + 1);
    assert(!sx7_get(v, SX7A_STARTUP_AT(SX7A_FIRST_LOCK), 4));
    chip.controller.link = NULL;
}
#endif

int main(void)
{
    uint8_t *r = chip.registers;
    chip.irq[116 - 32] = 116;
#ifdef LUMO_SX7B_DRAW
    const uint32_t plane = SX7_PRIMARY, page = SX7_FIRST_SLOT;
    sx7_put(r, plane, 4, SX7_TARGET_X << 16);
    sx7_put(r, plane + 4, 4, SX7_TARGET_Y << 16);
#else
    const uint32_t plane = 0xf9540000, page = 0x1f50000;
#endif
    sx7_put(r, BLEND_MASK, 4, 0x800);
    sx7_put(r, plane + 8, 4, 0xc0000000 | page);
    sx7_put(r, plane + 0x10, 4, 0x01e001e0);
    sx7_put(r, plane + 0x20, 4, 0x800117);
    sx7_put(r, plane + 0x30, 4, 0x07800438);
    blend_tick(&chip, 0);
    assert(!edges && sx7_get(r, plane + 0x20, 4) == 0x800117);
    sx7_put(r, plane + 0x58, 4, page);
    blend_tick(&chip, chip.vblank);
#ifdef LUMO_SX7B_DRAW
    assert(edges == 1 && sx7_get(r, plane + 0x20, 4) == 0x800017);
    assert(sx7_get(chip.video, 0, 4) == 5);
#elif defined(LUMO_SX7_RECOVERY)
    assert(edges == 1 && sx7_get(r, plane + 0x20, 4) == 0x117);
#else
    assert(!edges && sx7_get(r, plane + 0x20, 4) == 0x800117);
#endif
    unsigned before = edges;
    blend_control(&chip, 0x80800);
    assert(!sx7_get(r, BLEND_STATUS, 1));
    sx7_put(r, TIMING_BASE + 0x34, 4, 2200);
    sx7_put(r, TIMING_BASE + 0x38, 4, 1125);
    sx7_put(r, TIMING_BASE + 0x3c, 4, 1920);
    sx7_put(r, TIMING_BASE + 0x40, 4, 1080);
    sx7_put(r, plane + 0x20, 4, 0x800117);
#ifdef LUMO_SX7A_488
    sx7a_mixer_access(&chip, plane + 0x20);
#else
    blend_tick(&chip, chip.vblank);
#endif
    assert(edges == before + 1 && sx7_get(r, BLEND_STATUS, 1) == 8);
#ifdef LUMO_SX7B_DRAW
    assert(sx7_get(chip.video, 0, 4) == 9);
#endif
#ifdef LUMO_SX7A_488
    assert(sx7_get(chip.video, BLEND_FIRST_MS, 4) == 16);
    assert(sx7_get(chip.video, BLEND_FIRST_MASK, 4) == 8);
    assert(sx7_get(chip.video, BLEND_MMIO, 4) == 1);
    first(SX7A_FIRST_PRIMARY, 0, sx7_next_frame(0), 0);
    /* The registers are byte addressable. An unrelated lane in the
     * global word cannot trigger a transition. Repeated writes count
     * as accesses, never as multiple show requests. */
    sx7a_overlay_write(chip.video, r, GATES_ARM, 0xf9541800, 2, 0xffff);
    sx7a_overlay_write(NULL, r, GATES_AV, 0x19541803, 1, 2);
    assert(!sx7_get(chip.video, GATES_ARM + 8, 4));
    for (unsigned slot = 0; slot < 2; slot++) {
        sx7_put(chip.video, 4, 4, slot);
        gate_write(GATES_ARM, 0xf9540840, 4, 4);
        gate_write(GATES_ARM, 0xf9541800, 4, 1u << 25);
        gate_write(GATES_ARM, 0xf9541803, 1, 2);
        gate_write(GATES_ARM, 0xf9541803, 1, 0);
        gate_write(GATES_ARM, 0xf9540840, 1, 0);
    }
    const unsigned counts[] = {6, 4, 2, 2, 1, 1, 3, 2};
    for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        assert(sx7_get(chip.video, GATES_ARM + 8 + 4 * i, 4) == counts[i]);
    }
    /* Two masters complete different halves of the request. A repeated
     * ARM write cannot claim the display CPU's transition. */
    gate_write(GATES_ARM, 0xf9541803, 1, 2);
    gate_write(GATES_DISPLAY, 0x19540840, 1, 4);
    gate_write(GATES_ARM, 0xf9541800, 4, 1u << 25);
    assert(sx7_get(chip.video, GATES_ARM + 16, 4) == 2);
    assert(sx7_get(chip.video, GATES_DISPLAY + 24, 4) == 1);
    gate_write(GATES_AV, 0x19540840, 1, 0);
    gate_write(GATES_DISPLAY, 0x19541803, 1, 0);
    assert(sx7_get(chip.video, GATES_AV + 36, 4) == 1);
    assert(sx7_get(chip.video, GATES_DISPLAY + 28, 4) == 1);
    startup();
#endif
    return 0;
}
