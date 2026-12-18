/* SPDX-License-Identifier: GPL-2.0-or-later */
/* I2C amplifier interface. SX7A selects the TI TAS5707 and the SX7B
 * comparison board selects the ST STA335BW (ST datasheet sections 6-7).
 * No PCM clock, DSP, speakers or host audio connection. */
#ifndef LUMO_AMP_H
#define LUMO_AMP_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define AMP_PORT 2u
#define AMP_FIFO 32u
#define AMP_START 2u
#define AMP_STOP 4u
#define AMP_NEXT 8u
#define AMP_COMMANDS (AMP_START | AMP_STOP | AMP_NEXT)
#ifdef LUMO_SX7A_488
#include "lumo-tas5707.h"
#define AMP_ADDRESS 0x1bu
#else
#define AMP_ADDRESS 0x1du
#define AMP_STATUS 0x2du
#endif

typedef struct {
#ifdef LUMO_SX7A_488
    TAS5707 tas;
#else
    uint8_t regs[AMP_STATUS + 1], coefficients[62][3];
#endif
    uint8_t sub, command, address, receive;
    uint8_t tx[AMP_FIFO], rx[AMP_FIFO];
    unsigned count, first, remaining;
    bool initialized, active, overrun;
    uint32_t writes, reads, stops, rejected;
} SX7Amp;

#ifndef LUMO_SX7A_488
static void amp_defaults(SX7Amp *a)
{
    static const uint8_t initial[] = {
        0x63, 0x80, 0xc2, 0x40, 0xc2, 0x5c, 0x10, 0xff, 0x60, 0x60, 0x60, 0x80,
        0, 0, 0, 0x40, 0x80, 0x77, 0x6a, 0x69, 0x6a, 0x69
    };
    memcpy(a->regs, initial, sizeof(initial));
    a->regs[0x27] = 0x2d;
    a->regs[0x28] = 0xc0;
    a->regs[0x2c] = 0x0c;
    a->regs[AMP_STATUS] = 0xff; /* Input PLL unlocked, no attached load. */
    for (unsigned i = 0; i < 62; ++i) {
        uint32_t value = 0;
        if ((i < 50 && i % 5 == 4) || i >= 60) {
            value = 0x400000;
        } else if ((i >= 50 && i <= 54) || i == 56 || i == 59) {
            value = 0x7fffff;
        } else if (i == 55) {
            value = 0x5a9df7;
        }
        a->coefficients[i][0] = value >> 16;
        a->coefficients[i][1] = value >> 8;
        a->coefficients[i][2] = value;
    }
    a->initialized = true;
}

static void amp_write_register(SX7Amp *a, unsigned reg, uint8_t value)
{
    if (reg >= AMP_STATUS || reg == 0x0d) {
        return;
    }
    if (reg != 0x26) {
        a->regs[reg] = value;
        return;
    }
    /* Rising command bits transfer one coefficient or a complete biquad. */
    unsigned index = a->regs[0x16] & 0x3fu;
    unsigned op = value & ~a->regs[reg] & 15u;
    a->regs[reg] = value;
    unsigned words = (op == 2 || op == 8) ? 5 : 1;
    if (index + words > 62) {
        return;
    }
    if (op == 1 || op == 2) {
        memcpy(&a->coefficients[index], &a->regs[0x17], words * 3);
    } else if (op == 4 || op == 8) {
        memcpy(&a->regs[0x17], &a->coefficients[index], words * 3);
    }
}
#endif

#ifdef LUMO_SX7A_488
static void amp_boundary(SX7Amp *a)
{
    if (a->tas.offset && !(a->address & 1)) {
        a->tas.partial++;
    }
    a->tas.offset = 0;
}
#endif

static void amp_restart(SX7Amp *a)
{
#ifdef LUMO_SX7A_488
    amp_boundary(a);
#endif
    a->count = a->remaining = a->first = 0;
    a->overrun = false;
}

static void amp_push(SX7Amp *a, uint8_t byte)
{
    if (a->count < AMP_FIFO) {
        a->tx[a->count++] = byte;
    } else {
        a->overrun = true;
    }
}

static uint8_t amp_pop(SX7Amp *a)
{
    if (!a->remaining || a->first >= AMP_FIFO) {
        return 0xff;
    }
    --a->remaining;
    return a->rx[a->first++];
}

static bool amp_transfer(SX7Amp *a, int64_t now)
{
    if (!a->initialized) {
#ifdef LUMO_SX7A_488
        tas5707_init(&a->tas);
        a->initialized = true;
#else
        amp_defaults(a);
#endif
    }
    if (a->overrun || a->count > AMP_FIFO || (a->address >> 1) != AMP_ADDRESS) {
        return false;
    }
    if (a->command == AMP_STOP && a->active) {
#ifdef LUMO_SX7A_488
        amp_boundary(a);
#endif
        a->active = false;
        a->stops++;
        return true;
    }
    if (a->command != AMP_START && !(a->command == AMP_NEXT && a->active)) {
        return false;
    }
    bool read = (a->address & 1u) != 0;
    unsigned skip = !read && a->command == AMP_START;
    if (!read && a->count < skip) {
        return false;
    }
    unsigned sub = skip ? a->tx[0] : a->sub;
    unsigned size = read ? a->receive : a->count - skip;
    if (size > AMP_FIFO || (read && (!size || a->count))) {
        return false;
    }
#ifdef LUMO_SX7A_488
    if (a->command == AMP_START) {
        amp_boundary(a);
    }
    uint8_t *data = read ? a->rx : a->tx + skip;
    if (!tas5707_access(&a->tas, &sub, read, data, size, now)) {
        return false;
    }
#else
    (void)now;
    if (sub > AMP_STATUS || sub + size > AMP_STATUS + 1) {
        return false;
    }
    if (read) {
        memcpy(a->rx, a->regs + sub, size);
    } else {
        for (unsigned i = 0; i < size; i++) {
            amp_write_register(a, sub + i, a->tx[skip + i]);
        }
    }
    sub += size;
#endif
    if (read) {
        a->first = 0;
        a->remaining = size;
        a->reads++;
    } else if (size) {
        a->writes++;
    }
    a->sub = sub;
    a->active = true;
    return true;
}

static bool amp_finish(SX7Amp *a, int64_t now)
{
    bool success = amp_transfer(a, now);
    a->count = a->command = 0;
    a->overrun = false;
    if (!success) {
        a->active = false;
        a->remaining = 0;
        a->rejected++;
    }
    return success;
}

#endif
