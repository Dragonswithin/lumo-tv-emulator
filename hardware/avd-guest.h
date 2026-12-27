/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest memory as the decoder process (hardware/avd-engine.c) reaches it.
 *
 * main() maps the shared RAM file and the host-only words at AVD_PAGE once,
 * and all decoder front ends use them from its single thread. Every guest
 * address comes from firmware or from a stream, so guest_as() checks the whole
 * range and all other access goes through it. A bad address reads as zero
 * and a store to it is dropped, with an entry in the ledger
 * (hardware/lumo-ledger.h). So does one that the chip's memory guard
 * (hardware/lumo-pman.h) keeps from the decoders.
 *
 * struct ring is the word queue that the decoders with a processor of their
 * own share with the AV firmware: write pointer, read pointer, start and
 * end, all addresses. */
#ifndef AVD_GUEST_H
#define AVD_GUEST_H

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "lumo-ledger.h"
#include "lumo-pman.h"

#define RAM_BYTES (2560ull << 20)

static uint8_t *ram;
static uint32_t *page;
static bool tracing;
static uint64_t decoder_now(void); /* TV time in ns, from avd-engine.c */

__attribute__((format(printf, 1, 2)))
static void trace(const char *format, ...)
{
    if (tracing) {
        va_list args;
        va_start(args, format);
        vprintf(format, args);
        va_end(args);
        fflush(stdout);
    }
}

/* The decoders address RAM directly. Its first GiB starts at zero: the ARM
 * driver places input rings above 256 MiB, where the AV core's own map has
 * I/O. That core reaches the same RAM from 0x40000000, and both views are
 * accepted because no decoder uses the rest of the first bank. The
 * second bank starts at 0x80000000 and follows 1.5 GiB into the file. */
static uint64_t guest_offset(uint32_t address)
{
    return address >= 0x80000000u ? address - 0x20000000u : address >= 0x40000000u ? address - 0x30000000u : address;
}

/* The address that the memory guard compares. */
static uint32_t guest_physical(uint32_t address)
{
    return address >= 0x80000000u ? address : guest_offset(address);
}

static void *guest_as(uint32_t kind, uint32_t address, uint64_t bytes)
{
    uint64_t offset = guest_offset(address);
    uint64_t limit = address < 0x80000000u ? 1024ull << 20 : address < 0xc0000000u ? RAM_BYTES : 0;
    if (!bytes || offset >= limit || bytes > limit - offset) {
        if (bytes) {
            ledger_nothing(PMAN_DECODER, address, kind & PMAN_WRITE, 0);
        }
        return NULL;
    }
    return pman_pass(PMAN_DECODER, kind, guest_physical(address), bytes) ? ram + offset : NULL;
}

/* How many bytes in front of a checked address the decoders may read, up to
 * a limit. A model asks this before it looks where the chip does not, so
 * the memory guard neither stops nor reports it. */
static uint32_t guest_in_front(uint32_t address, uint32_t most)
{
    uint32_t have = 0, bank = address & 0x3fffffff;
    most = most < bank ? most : bank;
    while (have < most) {
        uint32_t last = guest_physical(address - have - 1);
        if (pman_page && !(pman_right(PMAN_DECODER, last).allowed & PMAN_READ)) {
            break;
        }
        have += (last & 0xfff) + 1; /* the guard's regions consist of such pages */
    }
    return have < most ? have : most;
}

/* Memory that a decoder reads and writes. */
static void *guest(uint32_t address, uint64_t bytes)
{
    return guest_as(PMAN_READ | PMAN_WRITE, address, bytes);
}

static uint32_t get(uint32_t address)
{
    uint32_t *word = address & 3 ? NULL : guest_as(PMAN_READ, address, 4);
    return word ? __atomic_load_n(word, __ATOMIC_ACQUIRE) : 0;
}

static void put(uint32_t address, uint32_t value)
{
    uint32_t *word = address & 3 ? NULL : guest_as(PMAN_WRITE, address, 4);
    if (word) {
        __atomic_store_n(word, value, __ATOMIC_RELEASE);
    }
}

struct ring { uint32_t at, write, read, start, words; };

static bool ring_open(struct ring *r, uint32_t at)
{
    *r = (struct ring){at, get(at), get(at + 4), get(at + 8), 0};
    uint32_t end = get(at + 12);
    if (end <= r->start || (end - r->start) & 3 || !guest(r->start, end - r->start) ||
        r->write - r->start >= end - r->start || r->read - r->start >= end - r->start ||
        (r->write | r->read | r->start) & 3) {
        return false;
    }
    r->words = (end - r->start) / 4;
    return true;
}

static uint32_t ring_at(const struct ring *r, uint32_t from, unsigned n)
{
    return r->start + 4 * (((from - r->start) / 4 + n) % r->words);
}

/* Words waiting for the reader. One word always stays free. */
static uint32_t ring_used(const struct ring *r)
{
    return ((r->write - r->read) / 4 + r->words) % r->words;
}

#endif
