/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest memory as the decoder process (hardware/avd-engine.c) reaches it.
 *
 * main() maps the shared RAM file and the host-only words at AVD_PAGE once,
 * and all decoder front ends use them from its single thread. Every guest
 * address comes from firmware or from a stream, so guest() checks the whole
 * range and all other access goes through it. A bad address reads as zero
 * and a store to it is dropped.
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

#define RAM_BYTES (2560ull << 20)

static uint8_t *ram;
static uint32_t *page;
static bool tracing;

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
static void *guest(uint32_t address, uint64_t bytes)
{
    uint64_t offset = address, limit = 1024ull << 20;
    if (address >= 0x80000000u) {
        offset = address - 0x20000000u;
        limit = address < 0xc0000000u ? RAM_BYTES : 0;
    } else if (address >= 0x40000000u) {
        offset = address - 0x30000000u;
    }
    return bytes && offset < limit && bytes <= limit - offset ? ram + offset : NULL;
}

static uint32_t get(uint32_t address)
{
    uint32_t *word = address & 3 ? NULL : guest(address, 4);
    return word ? __atomic_load_n(word, __ATOMIC_ACQUIRE) : 0;
}

static void put(uint32_t address, uint32_t value)
{
    uint32_t *word = address & 3 ? NULL : guest(address, 4);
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
