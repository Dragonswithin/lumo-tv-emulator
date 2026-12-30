/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the guest did that no model answers.
 *
 * Most registers of the SX7 are plain storage here, an address with nothing
 * behind it reads as zero, and a decoder skips work that it cannot do. On an
 * M60-D1 the same can hang a bus, restart the board or leave a picture out.
 * Registers in a page mapped as ordinary memory work here and not there.
 * Every engine therefore writes such events into one table on the host-only
 * page, which sim/sx7a_ledger.py reads. Nothing here changes what the guest
 * sees.
 *
 * A row is one class, one requester and one block of 256 bytes, or for
 * LEDGER_REFUSED one kind of work. Reads and writes count separately. The
 * program address belongs to the first event of the row.
 *
 * All processes of the board share the table. New rows and counts take the
 * lock, which only spins. ledger_register keeps the row of each register
 * block, so a known one costs two loads and an addition. Its caller has to
 * hold a lock of its own, and one process counts one requester that way. */
#ifndef LUMO_LEDGER_H
#define LUMO_LEDGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LEDGER_PAGE 0x93000u
#define LEDGER_V1   0x3147444cu /* "LDG1" */
#define LEDGER_ROWS 1000u
#define LEDGER_BLOCK 256u
enum { LEDGER_MAGIC, LEDGER_LOCK, LEDGER_USED, LEDGER_LOST, LEDGER_FIRST_ROW = 8 };
enum { LEDGER_ROW_KEY, LEDGER_ROW_PLACE, LEDGER_ROW_FIRST, LEDGER_ROW_READS, LEDGER_ROW_WRITES,
       LEDGER_ROW_PC, LEDGER_ROW_FIRST_MS, LEDGER_ROW_LAST_MS, LEDGER_ROW_WORDS };

/* A key is the class and, from bit 8, the requester: a security group of
 * lumo-pman.h, or LEDGER_DEVICE for a controller that QEMU does not name. */
enum { LEDGER_NOTHING = 1, LEDGER_REGISTER, LEDGER_REFUSED, LEDGER_SECURE, LEDGER_MAPPED };
#define LEDGER_DEVICE 31u

/* The places of LEDGER_REFUSED. sim/sx7a_ledger.py has the words. */
enum { REFUSED_CODEC = 1, REFUSED_FORMAT, REFUSED_DEMUX_INPUT, REFUSED_COMMAND, REFUSED_EVENT,
       REFUSED_STORES, REFUSED_VP9, REFUSED_STOPPED, REFUSED_TORN, REFUSED_HALT,
       REFUSED_VP9_CONTEXT, REFUSED_VP9_REFERENCE, REFUSED_AVC_SIZE };

static uint32_t *ledger_page;
static uint32_t (*ledger_ms)(void); /* the guest's clock, or NULL */

static inline void ledger_attach(uint8_t *video, uint32_t (*ms)(void))
{
    ledger_ms = ms;
    ledger_page = (uint32_t *)(video + LEDGER_PAGE);
    __atomic_store_n(&ledger_page[LEDGER_MAGIC], LEDGER_V1, __ATOMIC_RELEASE);
}

/* Count one event and return the index of its row, or LEDGER_ROWS. */
static inline unsigned ledger_note(unsigned class, unsigned who, uint32_t place, uint32_t first,
                                   bool write, uint32_t pc)
{
    if (!ledger_page) {
        return LEDGER_ROWS;
    }
    uint32_t key = class | who << 8, now = ledger_ms ? ledger_ms() : 0;
    while (__atomic_exchange_n(&ledger_page[LEDGER_LOCK], 1, __ATOMIC_ACQUIRE)) {
    }
    uint32_t *row = ledger_page + LEDGER_FIRST_ROW, used = ledger_page[LEDGER_USED];
    unsigned n = 0;
    for (; n < used && (row[LEDGER_ROW_KEY] != key || row[LEDGER_ROW_PLACE] != place); n++) {
        row += LEDGER_ROW_WORDS;
    }
    if (n == LEDGER_ROWS) {
        ledger_page[LEDGER_LOST]++;
    } else {
        if (n == used) {
            row[LEDGER_ROW_KEY] = key;
            row[LEDGER_ROW_PLACE] = place;
            row[LEDGER_ROW_FIRST] = first;
            row[LEDGER_ROW_READS] = row[LEDGER_ROW_WRITES] = 0;
            row[LEDGER_ROW_PC] = pc;
            row[LEDGER_ROW_FIRST_MS] = now;
            __atomic_store_n(&ledger_page[LEDGER_USED], used + 1, __ATOMIC_RELEASE);
        }
        row[write ? LEDGER_ROW_WRITES : LEDGER_ROW_READS]++;
        row[LEDGER_ROW_LAST_MS] = now;
    }
    __atomic_store_n(&ledger_page[LEDGER_LOCK], 0, __ATOMIC_RELEASE);
    return n;
}

/* An access to an address without memory or registers. */
static inline void ledger_nothing(unsigned who, uint32_t address, bool write, uint32_t pc)
{
    ledger_note(LEDGER_NOTHING, who, address & ~(LEDGER_BLOCK - 1), address, write, pc);
}

/* A normal-world access to a register page of secure code. */
static inline void ledger_secure(unsigned who, uint32_t reg, bool write, uint32_t pc)
{
    ledger_note(LEDGER_SECURE, who, reg & ~(LEDGER_BLOCK - 1), reg, write, pc);
}

/* A register through a page mapped as ordinary memory. The chip may then merge, repeat or keep back the access. */
static inline void ledger_mapped(unsigned who, uint32_t reg, bool write, uint32_t pc)
{
    ledger_note(LEDGER_MAPPED, who, reg & ~(LEDGER_BLOCK - 1), reg, write, pc);
}

/* A decoder or the 2D engine leaves out work. detail is the word that it could not handle. */
static inline void ledger_refused(unsigned who, unsigned reason, uint32_t detail)
{
    ledger_note(LEDGER_REFUSED, who, reason, detail, false, 0);
}

/* An access to the register file. pc is only asked for a new row. The time of
 * the last access is not kept for registers. */
static inline void ledger_register(unsigned who, uint32_t reg, bool write, uint32_t (*pc)(void *), void *opaque)
{
    static uint16_t known[0x10000000u / LEDGER_BLOCK]; /* row plus one */
    uint16_t *row = &known[(reg & 0x0fffffffu) / LEDGER_BLOCK];
    if (!ledger_page) {
        return;
    }
    if (!*row) {
        *row = 1 + ledger_note(LEDGER_REGISTER, who, reg & ~(LEDGER_BLOCK - 1), reg, write, pc ? pc(opaque) : 0);
    } else if (*row <= LEDGER_ROWS) {
        ledger_page[LEDGER_FIRST_ROW + (*row - 1) * LEDGER_ROW_WORDS +
                    (write ? LEDGER_ROW_WRITES : LEDGER_ROW_READS)]++;
    }
}

#endif
