/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Drive the HDMI 1 retimer through the I2C registers in the order the stock
 * kernel driver uses, on the master it shares with the amplifier, the
 * converter and the light sensor. Checks the clock status bit, standby,
 * register storage, refused transfers and that other devices' traffic
 * neither reaches nor disturbs it. A virtual clock stands in for QEMU's. */
#include <assert.h>
#include <stddef.h>
#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#define QEMU_CLOCK_VIRTUAL 0
#include "../hardware/lumo-amp.h"

static uint32_t sx7_get(uint8_t *bus, uint32_t address, unsigned size);
static void sx7_put(uint8_t *bus, uint32_t address, unsigned size, uint32_t value);
#include "../hardware/lumo-frcx.h"
#include "../hardware/lumo-light.h"
#include "../hardware/lumo-retimer.h"

typedef struct {
    SX7Amp amp;
    SX7Frcx frcx;
    SX7Light light;
    SX7Retimer retimer;
    uint8_t registers[0x4000];
    _Alignas(SX7DdcReport) uint8_t video[0x8000];
    int64_t i2c_due[4];
    unsigned irq[160];
} SX7;
static SX7 board;
static int64_t now = 1;
static uint32_t capture_route;

static int64_t qemu_clock_get_ns(int kind)
{
    assert(kind == QEMU_CLOCK_VIRTUAL);
    return now;
}

static void qemu_set_irq(unsigned index, bool asserted)
{
    assert(index < 160);
    (void)asserted;
}

/* No host here sets the converter's event mask (tests/sx7a_gpio.c does). */
static void gpio_pulse(SX7 *s, unsigned pin)
{
    (void)s;
    (void)pin;
    assert(!"Unexpected event pulse");
}

#include "../hardware/lumo-i2c.h"

static uint8_t *at(uint8_t *bus, uint32_t address, unsigned size)
{
    if (bus == board.video) {
        assert(address + size <= sizeof(board.video));
        return bus + address;
    }
    if (address == SX7A_CAP_ROUTE) {
        return (uint8_t *)&capture_route;
    }
    assert(bus == board.registers && size == 1 && address - I2C_BASE < sizeof(board.registers));
    return bus + (address - I2C_BASE);
}

static uint32_t sx7_get(uint8_t *bus, uint32_t address, unsigned size)
{
    uint32_t value = 0;
    memcpy(&value, at(bus, address, size), size);
    return value;
}

static void sx7_put(uint8_t *bus, uint32_t address, unsigned size, uint32_t value)
{
    memcpy(at(bus, address, size), &value, size);
}

enum { MASTER = 0xf502d080, OK = 1, ENDED = 2, NACK = 5 };

static void post(uint32_t offset, uint8_t value)
{
    uint32_t word = i2c_write(&board, MASTER + offset, value);
    sx7_put(board.registers, MASTER + offset, 1, word);
}

/* Issue one command with the master enabled and return its status. */
static uint8_t run(uint8_t command)
{
    post(0, 1 | command);
    now = board.i2c_due[2];
    assert(now);
    i2c_tick(&board, now);
    uint8_t status = sx7_get(board.registers, MASTER + 12, 1);
    post(12, 15);
    return status;
}

/* The master's data register, decoded as lumo-sx7.c does. */
static uint8_t data(void)
{
    if (board.amp.active && (board.amp.address & 1)) {
        return amp_pop(&board.amp);
    }
    if (frcx_reading(&board.frcx)) {
        return frcx_pop(&board.frcx);
    }
    if (board.light.reading) {
        return light_pop(&board.light, board.video);
    }
    assert(board.retimer.reading);
    return retimer_pop(&board.retimer, board.video);
}

static uint8_t send(uint8_t address, unsigned count, uint8_t first, uint8_t second)
{
    post(4, address);
    for (unsigned i = 0; i < count; ++i) {
        post(8, i ? second : first);
    }
    return run(2);
}

static void store(uint8_t index, uint8_t value)
{
    assert(send(0x98, 2, index, value) == OK && run(4) == ENDED);
}

static uint8_t load(uint8_t index)
{
    assert(send(0x98, 1, index, 0) == OK);
    post(44, 1);
    post(4, 0x99);
    assert(!board.retimer.reading && run(2) == OK && board.retimer.reading);
    uint8_t value = data();
    assert(run(4) == ENDED && !board.retimer.reading);
    return value;
}

int main(void)
{
    const uint32_t clocks = 0x60c4, missing = 0x7000 + (2 * 256 + 0x98) * 4;
    for (unsigned i = 0; i < 160; ++i) {
        board.irq[i] = i;
    }
    /* Only the clock of switch channel 2, the HDMI 1 socket, counts. */
    assert(load(0x90) == 0xc2);
    sx7_put(board.video, clocks, 4, 1 | 2 | 8);
    assert(load(0x90) == 0xc2);
    sx7_put(board.video, clocks, 4, 4);
    assert(load(0x90) == 0xc4);
    /* The recovery sequence: standby, then normal operation. */
    store(2, 4);
    assert(load(0x90) == 0xc2 && load(2) == 4);
    store(2, 0xc0);
    assert(load(0x90) == 0xc4);
    store(2, 0);
    assert(load(0x90) == 0xc4 && load(2) == 0);
    /* The status is an input. Other registers keep their own byte. */
    store(0x90, 0xff);
    assert(load(0x90) == 0xc4);
    store(0xd0, 0x20);
    store(0xd1, 0x55);
    assert(load(0xd0) == 0x20 && load(0xd1) == 0x55 && load(0xd2) == 0);
    /* A write is complete after its first byte pair and nothing else. */
    assert(send(0x98, 0, 0, 0) == NACK && run(4) == NACK);
    assert(send(0x98, 3, 0xd0, 0x66) == NACK && load(0xd0) == 0x20);
    post(4, 0x98);
    post(8, 0xd0);
    assert(run(8) == NACK);
    post(44, 2);
    post(4, 0x99);
    assert(run(2) == NACK && !board.retimer.reading);
    /* The register number survives another device's message, whose bytes
     * do not reach this chip. */
    assert(send(0x98, 1, 0xd1, 0) == OK && run(4) == ENDED);
    assert(send(0x6c, 2, 2, 0x99) == OK && !board.retimer.active && run(4) == ENDED);
    assert(send(0x9a, 2, 0xd1, 0x77) == NACK);
    post(44, 1);
    post(4, 0x99);
    assert(run(2) == OK && data() == 0x55);
    /* An address write by the next message ends the read. */
    post(4, 0x6d);
    assert(!board.retimer.reading);
    /* Switching the master off drops a command in flight. */
    post(4, 0x98);
    post(8, 0xd1);
    post(8, 0x11);
    post(0, 1 | 2);
    assert(board.retimer.command == 2 && board.i2c_due[2] == now + 270000);
    post(0, 0);
    assert(!board.retimer.command && !board.i2c_due[2] && load(0xd1) == 0x55);
    /* Bytes written while a command runs refuse that command. */
    post(4, 0x98);
    post(8, 0xd1);
    post(0, 1 | 2);
    post(8, 0x22);
    now = board.i2c_due[2];
    i2c_tick(&board, now);
    assert(sx7_get(board.registers, MASTER + 12, 1) == NACK && load(0xd1) == 0x55);
    /* It answers on this master only and was never counted as missing. */
    assert(!sx7_get(board.video, missing, 4) && !sx7_get(board.video, missing + 4, 4));
    uint32_t other = MASTER - 0x1000;
    sx7_put(board.registers, other + 4, 1, 0x98);
    i2c_write(&board, other, 3);
    now = board.i2c_due[1];
    i2c_tick(&board, now);
    assert(sx7_get(board.registers, other + 12, 1) == NACK);
    assert(sx7_get(board.video, missing - 0x400, 4) == 1);
}
