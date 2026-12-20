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
#endif
    return 0;
}
