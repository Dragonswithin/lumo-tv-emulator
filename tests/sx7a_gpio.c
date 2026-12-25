/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the SX7's pin interrupts (hardware/lumo-gpio.h) and the converter's
 * use of one (hardware/lumo-frcx.h through hardware/lumo-i2c.h): enable and
 * status words of all 96 pins, clearing by writes of every size, and a
 * pulse for exactly the HDMI 5 events in the host's mask. The I2C transfer
 * of a converter command is covered in tests/sx7a_frcx.c, so frames go to
 * the converter directly here. */
#include <assert.h>
#include <stddef.h>
#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#define QEMU_CLOCK_VIRTUAL 0
/* The bus side of these devices goes unused here, never a check of this file. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../hardware/lumo-amp.h"

static uint32_t sx7_get(uint8_t *bus, uint32_t address, unsigned size);
static void sx7_put(uint8_t *bus, uint32_t address, unsigned size, uint32_t value);
#include "../hardware/lumo-frcx.h"
#include "../hardware/lumo-frcx-reset.h"
#include "../hardware/lumo-light.h"
#include "../hardware/lumo-retimer.h"

typedef struct {
    SX7Amp amp;
    SX7Frcx frcx;
    SX7Light light;
    SX7Retimer retimer;
    uint8_t registers[0x4000], pins[0x100];
    _Alignas(SX7DdcReport) uint8_t video[0x8000];
    int64_t i2c_due[4];
    unsigned irq[160];
} SX7;
static SX7 board;
static int64_t now = 1;
static uint32_t capture_route;
static bool line;
static unsigned rises;

static int64_t qemu_clock_get_ns(int kind)
{
    assert(kind == QEMU_CLOCK_VIRTUAL);
    return now;
}

static void qemu_set_irq(unsigned index, bool asserted)
{
    if (index == 64 - 32) {
        rises += asserted && !line;
        line = asserted;
    }
}

#include "../hardware/lumo-gpio.h"
#include "../hardware/lumo-i2c.h"
#pragma GCC diagnostic pop

static uint8_t *at(uint8_t *bus, uint32_t address, unsigned size)
{
    assert(!(address % size));
    if (bus == board.video) {
        assert(address + size <= sizeof(board.video));
        return bus + address;
    }
    assert(bus == board.registers);
    if (address == SX7A_CAP_ROUTE) {
        return (uint8_t *)&capture_route;
    }
    if (address - GPIO_BASE < sizeof(board.pins)) {
        return board.pins + (address - GPIO_BASE);
    }
    assert(address - I2C_BASE < sizeof(board.registers));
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

/* A host write the way lumo-sx7.c makes one: hook first, then storage. */
static void store(uint32_t offset, unsigned size, uint32_t value)
{
    sx7_put(board.registers, GPIO_BASE + offset, size,
            gpio_write(&board, GPIO_BASE + offset, size, value));
}

static uint32_t load(uint32_t offset)
{
    return sx7_get(board.registers, GPIO_BASE + offset, 2);
}

static void pin_words(void)
{
    /* First pin, enable word and status word of each group, as the stock
     * driver addresses them. */
    static const uint8_t groups[12][3] = {
        {0, 0x16, 0x18}, {8, 0x36, 0x18}, {16, 0x56, 0x58}, {24, 0x76, 0x58},
        {32, 0x96, 0x98}, {40, 0xb6, 0x98}, {48, 0xd6, 0xd8}, {56, 0xf6, 0xd8},
        {64, 0x2a, 0x2c}, {72, 0x32, 0x2c}, {80, 0x4a, 0x4c}, {88, 0x52, 0x4c},
    };
    for (unsigned g = 0; g < 12; ++g) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            unsigned pin = groups[g][0] + bit;
            uint32_t mark = 1u << (pin % 16);
            store(groups[g][1], 2, 0xffffu & ~(1u << bit));
            gpio_pulse(&board, pin); /* disabled, whatever its edge bit says */
            assert(!line && !load(groups[g][2]));
            store(groups[g][1], 2, 1u << bit | (bit & 1) << (bit + 8));
            gpio_pulse(&board, pin);
            assert(line && load(groups[g][2]) == mark);
            store(groups[g][2], 2, 0xffffu & ~mark);
            assert(line && load(groups[g][2]) == mark);
            store(groups[g][2], 2, mark);
            assert(!line && !load(groups[g][2]));
            store(groups[g][1], 2, 0);
        }
    }
    assert(rises == GPIO_PINS);
    /* Two pins of different groups hold the line until both are clear. */
    store(0x16, 2, 0x0105);
    store(0x52, 2, 0x0080);
    gpio_pulse(&board, 0);
    gpio_pulse(&board, 2);
    gpio_pulse(&board, 95);
    assert(load(0x18) == 5 && load(0x4c) == 0x8000 && rises == GPIO_PINS + 1);
    store(0x18, 1, 1);
    assert(line && load(0x18) == 4);
    /* A word write clears the status half and stores the other half. */
    store(0x18, 4, 0xabcd0004u);
    assert(line && !load(0x18) && load(0x1a) == 0xabcd && load(0x16) == 0x0105);
    store(0x4d, 1, 0x80);
    assert(!line && !load(0x4c));
    /* A write to status can never set a bit, and other words only store. */
    store(0x18, 2, 0xffff);
    store(0x00, 2, 0x1104);
    assert(!line && !load(0x18) && load(0x00) == 0x1104);
    assert(gpio_write(&board, GPIO_BASE - 4, 4, 0x12345678) == 0x12345678);
    assert(gpio_write(&board, GPIO_BASE + GPIO_BYTES, 4, 0x12345678) == 0x12345678);
}

static void command(unsigned number, const uint8_t *data, unsigned size)
{
    SX7Frcx *f = &board.frcx;
    uint8_t sum = 0;
    f->length = 6 + size + 1;
    memcpy(f->frame, (uint8_t[]){FRCX_HEAD, 0, number, number >> 8, size + 1, 0}, 6);
    if (size) {
        memcpy(f->frame + 6, data, size);
    }
    for (unsigned i = 1; i < 6 + size; ++i) {
        sum += f->frame[i];
    }
    f->frame[6 + size] = sum;
    unsigned frames = f->frames;
    f->position = f->size; /* the host has read the last reply */
    frcx_execute(f, now);
    assert(f->frames == frames + 1);
}

/* The checksum is 0 until the guest sets it. A new start gets it back, with
 * the table, only if the guest has told the converter to save. */
static void kept_settings(void)
{
    static const uint8_t none[4], sum[4] = {1, 2, 3, 4};
    uint8_t table[2 * BACKLIGHT_WORDS] = {0x67, 2};
    SX7ConverterFlash flash = {0};
    for (unsigned start = 0; start < 3; ++start) {
        memset(&board.frcx, 0, sizeof(board.frcx));
        frcx_restore(&board.frcx, &flash);
        command(FRCX_CHECKSUM, NULL, 0);
        assert(!memcmp(board.frcx.reply + 4, start == 2 ? sum : none, 4));
        assert(board.frcx.backlight.tables == (start == 2) && (start < 2 || board.frcx.backlight.table[0] == 0x267));
        command(BACKLIGHT_TABLE, table, sizeof(table));
        command(FRCX_CHECKSUM_SET, sum, sizeof(sum));
        if (start == 1) {
            command(FRCX_SAVE, NULL, 0);
        }
    }
    memset(&board.frcx, 0, sizeof(board.frcx));
}

/* Moves the cable and returns whether the host was interrupted. */
static bool plug(bool powered)
{
    unsigned before = rises;
    sx7_put(board.video, SX7A_CABLES, 4, powered ? SX7A_HDMI5_5V : 0);
    i2c_tick(&board, now);
    bool pulsed = rises != before;
    store(0x18, 2, 0xffff);
    assert(!line);
    return pulsed;
}

static void converter_events(void)
{
    store(0x16, 2, 0x0005);
    i2c_tick(&board, now);
    assert(!plug(true)); /* no mask yet: kept for the host's own question */
    command(FRCX_CALLBACKS, NULL, 0);
    assert(board.frcx.reply[4] == FRCX_HOTPLUG && board.frcx.reply[12] == 1);
    command(FRCX_CALLBACK_MASK, (uint8_t[]){0xf6, 0, 0, 0}, 4);
    assert(plug(false) && plug(true) && !plug(true));
    command(FRCX_CALLBACKS, NULL, 0);
    assert(board.frcx.reply[4] == FRCX_HOTPLUG && board.frcx.reply[5] == FRCX_HOTPLUG &&
           !board.frcx.reply[6] && board.frcx.reply[12] == 1 && !board.frcx.reply[16]);
    /* Every event pulses again, also while the host has not asked yet. */
    assert(plug(false) && plug(true));
    /* Without the pin the event waits, and enabling it later is silent. */
    store(0x16, 2, 0x0004);
    assert(!plug(false));
    store(0x16, 2, 0x0005);
    i2c_tick(&board, now);
    assert(!line && !load(0x18));
    /* A host that masks power changes still hears of a new signal. */
    command(FRCX_CALLBACK_MASK, (uint8_t[]){1 << FRCX_SIGNAL, 0, 0, 0}, 4);
    assert(!plug(true));
    unsigned before = rises;
    frcx_event(&board.frcx, FRCX_SIGNAL, 0);
    i2c_tick(&board, now);
    assert(line && rises == before + 1 && load(0x18) == 1);
    command(FRCX_CALLBACK_MASK, (uint8_t[]){0}, 1); /* not a mask */
    assert(board.frcx.announced == 1 << FRCX_SIGNAL);
}

static void power_on(void)
{
    memset(&board, 0, sizeof(board));
    for (unsigned i = 0; i < 160; ++i) {
        board.irq[i] = i;
    }
}

int main(void)
{
    power_on();
    pin_words();
    kept_settings();
    power_on();
    converter_events();
    return 0;
}
