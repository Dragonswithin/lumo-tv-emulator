/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional M60-D1 ambient light input. Model only the group 215 JSA1130
 * driver's I2C transactions. Raw counts have no assumed lux calibration.
 * The ARM guest alone configures and reads the device. The host selects
 * whether it is wired before power-on and supplies a 12-bit stimulus. */
#ifndef LUMO_SX7A_LIGHT_H
#define LUMO_SX7A_LIGHT_H

#include <stdbool.h>
#include <stdint.h>

#define LIGHT_PORT 2u
#define LIGHT_ADDRESS 0x44u
#define LIGHT_START 2u
#define LIGHT_STOP 4u
#define LIGHT_COMMANDS 14u
#define LIGHT_INPUT 0x6500u
#define LIGHT_PRESENT 0x80000000u
#define LIGHT_MASK 0xfffu
#define LIGHT_WRITES (LIGHT_INPUT + 4)
#define LIGHT_INITS (LIGHT_INPUT + 8)
#define LIGHT_READS (LIGHT_INPUT + 12)
#define LIGHT_PAIRS (LIGHT_INPUT + 16)
#define LIGHT_ERRORS (LIGHT_INPUT + 20)
#define LIGHT_LAST (LIGHT_INPUT + 24) /* LIGHT_PRESENT marks a complete read, including zero. */
#define LIGHT_DETACHED (LIGHT_INPUT + 28) /* Bench-only pending disconnect. */

typedef struct {
    uint8_t tx[2], count, command, wire, receive;
    uint8_t pointer, rx, progress;
    uint16_t sample;
    bool overrun, active, reading, available, latched, configured;
} SX7Light;

static bool light_present(uint32_t word)
{
    return (word & ~LIGHT_MASK) == LIGHT_PRESENT;
}

static void light_count(uint8_t *video, uint32_t at)
{
    uint32_t n = sx7_get(video, at, 4);
    if (n != UINT32_MAX) {
        sx7_put(video, at, 4, n + 1);
    }
}

/* Another device may use this master between the two channel reads.
 * The register pointer and conversion belong to the sensor, not the FIFO. */
static void light_release(SX7Light *l)
{
    l->count = l->command = 0;
    l->active = l->reading = l->available = l->overrun = false;
}

static void light_push(SX7Light *l, uint8_t data)
{
    if (l->command || l->count == sizeof(l->tx)) {
        l->overrun = true;
    } else {
        l->tx[l->count++] = data;
    }
}

static bool light_write(SX7Light *l, uint8_t *video)
{
    /* plfApp JSA1130_Initialize programs 01..05 in order.
     * GetChannelData can write 02 again after a sample. Registers 03 to 05
     * are the limits of an alarm that is not modeled. That the chip takes
     * any value there is inferred. */
    static const uint8_t settings[] = {0x42, 0x00, 0, 0, 0};
    uint8_t reg = l->tx[0];
    if (l->count == 1 && (reg == 6 || reg == 7)) {
        l->pointer = reg;
        return true;
    }
    if (l->count != 2 || !reg || reg > sizeof(settings) || (reg < 3 && l->tx[1] != settings[reg - 1])) {
        return false;
    }
    l->pointer = 0;
    if (reg == 1) {
        l->progress = 0;
        l->configured = l->latched = false;
        sx7_put(video, LIGHT_LAST, 4, 0);
    }
    if (reg == l->progress + 1) {
        if (++l->progress == sizeof(settings)) {
            l->configured = true;
            light_count(video, LIGHT_INITS);
        }
    } else if (!l->configured) {
        l->progress = 0;
    }
    light_count(video, LIGHT_WRITES);
    return true;
}

static bool light_transfer(SX7Light *l, uint8_t *video)
{
    uint32_t input = sx7_get(video, LIGHT_INPUT, 4);
    if (l->overrun || (l->wire >> 1) != LIGHT_ADDRESS || !light_present(input)) {
        return false;
    }
    if (l->command == LIGHT_STOP) {
        bool ok = l->active && !l->count;
        light_release(l);
        return ok;
    }
    if (l->command != LIGHT_START) {
        return false;
    }
    l->active = true;
    l->reading = (l->wire & 1) != 0;
    if (!l->reading) {
        return light_write(l, video);
    }
    if (l->count || l->receive != 1 || !l->configured || !l->pointer) {
        return false;
    }
    /* Index 7 then 6. Hold the low byte stable if the virtual light
     * changes between requests. Count only bytes removed from the FIFO. */
    if (l->pointer == 7) {
        /* A repeated high-byte request replaces the conversion. It only
         * forms a pair if the master consumes this new FIFO byte. */
        l->latched = false;
    }
    if (!l->latched) {
        l->sample = input & LIGHT_MASK;
    }
    l->rx = l->pointer == 7 ? l->sample >> 8 : l->sample & 0xff;
    l->available = true;
    return true;
}

static bool light_finish(SX7Light *l, uint8_t *video)
{
    bool ok = light_transfer(l, video);
    l->count = l->command = 0;
    if (!ok) {
        light_release(l);
        l->latched = false;
        if (!l->configured) {
            l->progress = 0;
        }
        light_count(video, LIGHT_ERRORS);
    }
    return ok;
}

static uint8_t light_pop(SX7Light *l, uint8_t *video)
{
    if (!l->available) {
        return 0xff;
    }
    l->available = false;
    light_count(video, LIGHT_READS);
    if (l->pointer == 6 && l->latched) {
        sx7_put(video, LIGHT_LAST, 4, LIGHT_PRESENT | l->sample);
        light_count(video, LIGHT_PAIRS);
    }
    l->latched = l->pointer == 7;
    return l->rx;
}

#endif
