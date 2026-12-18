/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Drive the same I2C register interface as the guest, with a virtual clock. */
#include <assert.h>
#include <stddef.h>
#include "../hardware/lumo-amp.h"

#define LUMO_SX7B_DRAW 1
#define QEMU_CLOCK_VIRTUAL 0
typedef struct {
    SX7Amp amp;
    uint8_t registers[0x4000], video[36];
    int64_t i2c_due[4];
    unsigned irq[160];
} SX7;
static SX7 board;
static int64_t now = 1;
static bool lines[160];

static int64_t qemu_clock_get_ns(int kind)
{
    assert(kind == QEMU_CLOCK_VIRTUAL);
    return now;
}

static void qemu_set_irq(unsigned index, bool asserted)
{
    assert(index < 160);
    lines[index] = asserted;
}

static uint32_t sx7_get(uint8_t *bus, uint32_t address, unsigned size);
static void sx7_put(uint8_t *bus, uint32_t address, unsigned size, uint32_t value);
#include "../hardware/lumo-i2c.h"

static uint8_t *checked(uint8_t *bus, uint32_t address, unsigned size)
{
    if (bus == board.video) {
        assert(size == 4 && address >= 20 && address <= 32 && !(address & 3));
        return bus + address;
    }
    assert(bus == board.registers && size == 1 && address - I2C_BASE < sizeof(board.registers));
    return bus + (address - I2C_BASE);
}

static uint32_t sx7_get(uint8_t *bus, uint32_t address, unsigned size)
{
    uint8_t *p = checked(bus, address, size);
    uint32_t v = 0;
    for (unsigned i = 0; i < size; ++i) {
        v |= (uint32_t)p[i] << (8 * i);
    }
    return v;
}

static void sx7_put(uint8_t *bus, uint32_t address, unsigned size, uint32_t value)
{
    uint8_t *p = checked(bus, address, size);
    for (unsigned i = 0; i < size; ++i) {
        p[i] = value >> (8 * i);
    }
}

#define PORT (I2C_BASE + (AMP_PORT << 12))
#define IRQ (83 - 32)

static void post(uint32_t off, uint8_t value)
{
    uint32_t word = i2c_write(&board, PORT + off, value);
    sx7_put(board.registers, PORT + off, 1, word);
}

static void finish(uint8_t flags)
{
    now = board.i2c_due[AMP_PORT];
    assert(now && !lines[IRQ]);
    i2c_tick(&board, now - 1);
    assert(!lines[IRQ]);
    i2c_tick(&board, now);
    assert(lines[IRQ] && sx7_get(board.registers, PORT + 12, 1) == flags);
    post(12, 15);
    assert(!lines[IRQ] && !board.i2c_due[AMP_PORT]);
}

static void run(uint8_t command, uint8_t expected)
{
    post(0, I2C_ENABLE | command);
    assert(sx7_get(board.registers, PORT, 1) == I2C_ENABLE);
    finish(expected);
}

static void start(uint8_t sub)
{
    post(4, 0x3a);
    post(8, sub);
}

int main(void)
{
    SX7Amp *a = &board.amp;
    const uint8_t nack = I2C_DONE | I2C_NACK;
    for (unsigned i = 0; i < 160; i++) {
        board.irq[i] = i;
    }
    post(4, 0x38);
    run(AMP_START, nack);
    assert(!a->initialized);
    start(7);
    post(8, 0x48);
    post(0, 1 | AMP_START);
    assert(board.i2c_due[AMP_PORT] == now + 3 * 90000);
    finish(I2C_DONE);
    assert(a->regs[0] == 0x63 && a->regs[7] == 0x48);
    post(8, 0x62);
    run(AMP_NEXT, I2C_DONE);
    assert(a->regs[8] == 0x62);
    run(AMP_STOP, I2C_ENDED);
    start(7);
    run(AMP_START, I2C_DONE);
    post(4, 0x3b);
    post(44, 2);
    run(AMP_START, I2C_DONE);
    assert(amp_pop(a) == 0x48 && amp_pop(a) == 0x62 && amp_pop(a) == 0xff);
    run(AMP_STOP, I2C_ENDED);
    assert(sx7_get(board.video, 20, 4) == 2 && sx7_get(board.video, 24, 4) == 1);
    assert(sx7_get(board.video, 28, 4) == 2 && !sx7_get(board.video, 32, 4));
    run(AMP_NEXT, nack);
    start(0);
    for (unsigned i = 0; i < AMP_FIFO; i++) {
        post(8, i);
    }
    run(AMP_START, nack);
    start(AMP_STATUS);
    post(8, 0);
    run(AMP_START, I2C_DONE);
    assert(a->regs[AMP_STATUS] == 0xff);
    start(AMP_STATUS);
    run(AMP_START, I2C_DONE);
    post(4, 0x3b);
    post(44, 2);
    run(AMP_START, nack);
    start(0);
    run(AMP_START, I2C_DONE);
    post(4, 0x3b);
    post(44, AMP_FIFO + 1);
    run(AMP_START, nack);
    start(7);
    post(8, 0);
    post(0, I2C_ENABLE | AMP_START);
    post(8, 6);
    finish(nack);
    assert(a->regs[7] == 0x48 && sx7_get(board.video, 32, 4) == 5);
    start(7);
    post(0, I2C_ENABLE | AMP_START);
    post(0, 0);
    assert(!a->active && !a->command && !board.i2c_due[AMP_PORT] && !lines[IRQ]);

    start(0x16);
    post(8, 5);
    for (unsigned i = 0; i < 15; ++i) {
        post(8, i);
    }
    post(8, 2);
    run(AMP_START, I2C_DONE);
    assert(a->coefficients[9][2] == 14);
    amp_write_register(a, 0x26, 0);
    memset(a->regs + 0x17, 0, 15);
    amp_write_register(a, 0x26, 8);
    assert(a->regs[0x25] == 14);
    amp_write_register(a, 0x16, 61);
    amp_write_register(a, 0x26, 2);
    assert(a->coefficients[61][0] == 0x40);
    return 0;
}
