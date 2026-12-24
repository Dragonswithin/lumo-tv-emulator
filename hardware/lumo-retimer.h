/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HDMI 1 retimer of the SX7A 488 board, a PS8409 at seven-bit address 0x4c
 * on the I2C master that stock Linux names i2c-1. The stock connection
 * manager polls register 0x90 every half second while HDMI 1 has no stable
 * picture. Bit 2 there means that the chip sees a steady TMDS clock at its
 * input. On every fourth such answer in a row the software holds the chip in
 * standby (register 2, bit 2) for 100 ms. On the twelfth it pulls hot plug
 * low for half a second.
 *
 * This endpoint keeps the bytes the host writes and answers the clock bit
 * from SX7A_CLOCKS, which lumo-receiver.h publishes for the connected
 * sources. The other bits are those that were read
 * on a TV. Standby clears the clock bit but does not interrupt the picture. Every
 * other register reads back its last write and starts at zero, since the
 * chip's own defaults are not known. Only the transfers of the stock driver
 * are accepted: a register number alone, a number with one byte, and a read
 * of one byte.
 *
 * lumo-i2c.h owns the bus registers, timing and interrupt, and hands this
 * file the FIFO bytes and one command at a time. */
#ifndef LUMO_RETIMER_H
#define LUMO_RETIMER_H

#include <stdbool.h>
#include <stdint.h>
#include "lumo-connectors.h"

#define RETIMER_PORT 2u
#define RETIMER_ADDRESS 0x4cu
#define RETIMER_START 2u
#define RETIMER_STOP 4u
#define RETIMER_COMMANDS 14u
#define RETIMER_POWER 0x02u
#define RETIMER_STANDBY 0x04u
#define RETIMER_STATUS 0x90u
#define RETIMER_CLOCK 0xc4u    /* as read on a TV while a source started */
#define RETIMER_NO_CLOCK 0xc2u /* likewise */
#define RETIMER_CHANNEL (1u << 2) /* HDMI 1 in the receiver's switch order. */

typedef struct {
    uint8_t registers[256];
    uint8_t tx[2], count, command, wire, receive, pointer;
    bool overrun, active, reading;
} SX7Retimer;

/* End the message. The register number stays with the chip, because the
 * other devices of this master may be addressed before the read. */
static void retimer_release(SX7Retimer *r)
{
    r->count = r->command = 0;
    r->overrun = r->active = r->reading = false;
}

static void retimer_push(SX7Retimer *r, uint8_t data)
{
    if (r->command || r->count == sizeof(r->tx)) {
        r->overrun = true;
    } else {
        r->tx[r->count++] = data;
    }
}

static bool retimer_transfer(SX7Retimer *r)
{
    if (r->overrun) {
        return false;
    }
    if (r->command == RETIMER_STOP) {
        bool ok = r->active && !r->count;
        retimer_release(r);
        return ok;
    }
    if (r->command != RETIMER_START) {
        return false;
    }
    r->active = true;
    r->reading = (r->wire & 1) != 0;
    if (r->reading) {
        return !r->count && r->receive == 1;
    }
    if (!r->count) {
        return false;
    }
    r->pointer = r->tx[0];
    if (r->count == 2) {
        r->registers[r->pointer] = r->tx[1];
    }
    return true;
}

/* Complete the pending command. A false result is a NACK. */
static bool retimer_finish(SX7Retimer *r)
{
    bool ok = retimer_transfer(r);
    r->count = r->command = 0;
    if (!ok) {
        retimer_release(r);
    }
    return ok;
}

static inline uint8_t retimer_pop(const SX7Retimer *r, uint8_t *video)
{
    if (r->pointer != RETIMER_STATUS) {
        return r->registers[r->pointer];
    }
    bool clock = sx7_get(video, SX7A_CLOCKS, 4) & RETIMER_CHANNEL;
    return clock && !(r->registers[RETIMER_POWER] & RETIMER_STANDBY) ? RETIMER_CLOCK : RETIMER_NO_CLOCK;
}

#endif
