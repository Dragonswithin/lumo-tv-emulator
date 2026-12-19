/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The timing model can see observation counters and access order only.
 * It never has a pointer to guest memory or to a bus value. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../hardware/lumo-markers.h"

/* The runtime table's counter offsets for group 215 (four slots of the count
 * area at SX7B_FIRST + 2048). The machine reads them from LUMO_SX7_MARKERS. */
unsigned sx7a_turing_offset[4] = { 2356u, 2360u, 2368u, 2372u };

#define SX7_OTP_COUNT 8192u
static uint8_t page[8272];

static uint32_t sx7_get(uint8_t *buffer, uint32_t off, unsigned size)
{
    if (size == 1) {
        assert(buffer == page && off >= 2048 && off < 3072);
        return buffer[off];
    }
    assert(buffer == page && size == 4 && off >= 4192 && off + size <= sizeof(page) && !(off % 4));
    uint32_t value;
    memcpy(&value, buffer + off, size);
    return value;
}

static void sx7_put(uint8_t *buffer, uint32_t off, unsigned size, uint32_t value)
{
    if (size == 1) {
        assert(buffer == page && off >= 7292 && off < 7292 + 256);
        assert(value <= UINT8_MAX);
        buffer[off] = (uint8_t)value;
        return;
    }
    assert(buffer == page && size == 4 && off >= 4192 && off + size <= sizeof(page) && !(off % 4));
    memcpy(buffer + off, &value, size);
}

#include "../hardware/lumo-polls.h"
#include "../hardware/lumo-turing.h"

static SX7ATuring unit;

static void reset(bool test)
{
    memset(page, 0, sizeof(page));
    unit = (SX7ATuring){0};
    sx7_put(page, SX7A_TURING_TABLE, 4, test ? SX7A_TURING_ROUNDS : 0);
}

static void prepare(unsigned cpu)
{
    page[SX7A_TURING_PREPARE + cpu]++;
    page[SX7A_TURING_LOAD + cpu]++;
    page[SX7A_TURING_INPUT + cpu]++;
}

static uint32_t access_word(unsigned cpu, unsigned off, bool write)
{
    return sx7a_turing_access(&unit, page, SX7A_TURING_BASE + off, 4, write, cpu);
}

static void submit(unsigned cpu, unsigned slot)
{
    for (unsigned off = 0x800; off <= 0x80c; off += 4) {
        assert(!access_word(cpu, off, true));
    }
    assert(!access_word(cpu, 0x3e4, true));
    assert(!access_word(cpu, slot, true));
    assert(!access_word(cpu, 0x300, true));
    assert(!access_word(cpu, 0x300, false));
    assert(!access_word(cpu, 0x300, true));
}

static void silent(unsigned cpu, unsigned rounds)
{
    while (rounds--) {
        assert(!access_word(cpu, 0x25c, false));
        assert(!access_word(cpu, 0x3e0, false));
    }
}

static void request(unsigned cpu)
{
    unsigned off = SX7_OTP_COUNT + 16 * cpu + 8;
    sx7_put(page, off, 4, sx7_get(page, off, 4) + 1);
    sx7a_turing_otp(&unit, page, cpu);
    sx7a_turing_otp(&unit, page, cpu); /* No new read. */
}

static void passive(void)
{
    reset(false);
    prepare(2);
    submit(2, 0x304);
    silent(2, 500000);
    assert(!access_word(2, 0x3e0, false));
    for (unsigned i = 0; i < 4096; i += 4) {
        assert(!access_word(2, i, false));
    }
    assert(sx7_get(page, 4196, 4) == 1);
    assert(page[4200] == 2 && !page[4201] && !page[4202] && page[4203] == TURING_SCANNED);
    assert(sx7_get(page, 4204, 4) == 500000 && sx7_get(page, 4208, 4) == 500001);
    assert(!access_word(2, 0x25c, true));
    assert(!access_word(2, 0x3e8, true));
    submit(1, 0x308);
    silent(1, 5);
    assert(!access_word(1, 0, false));
    assert(!access_word(1, 8, false));
    assert(page[4215] == TURING_INTERRUPTED);
}

static void timing(void)
{
    reset(true);
    for (unsigned i = 0; i < SX7A_TURING_LIMIT; i++) {
        unsigned cpu = i % 4;
        /* A request can migrate before entering this peripheral. */
        prepare((cpu + 1) % 4);
        request(cpu);
        submit(cpu, i % 2 ? 0x308 : 0x304);
        silent(cpu, 31);
        assert(!sx7a_turing_access(&unit, page, 0xf1045000u, 4, false, 2));
        assert(access_word(cpu, 0x25c, false) == 2);
        assert(!access_word(cpu, 0x3e0, false));
        assert(access_word(cpu, 0x25c, true) == 2);
        assert(!access_word(cpu, 0x3e8, true));
        assert(!access_word(cpu, 0x25c, true));
        assert(!access_word(cpu, 0x25c, false));
        page[SX7A_TURING_RETURN + cpu]++;
        unsigned row = 4200 + i * 12;
        assert(page[SX7A_TURING_ORIGINS + i] == cpu + 1);
        assert(page[row] == cpu && page[row + 1] == i % 2);
        assert(page[row + 2] == 1 && page[row + 3] == TURING_ACKED);
        assert(sx7_get(page, row + 4, 4) == 32 && sx7_get(page, row + 8, 4) == 32);
    }
    /* The next submission is counted, but no response or out-of-range record. */
    prepare(3);
    submit(3, 0x304);
    silent(3, 33);
    assert(sx7_get(page, 4196, 4) == 257);
    assert(!sx7_get(page, 4200 + 256 * 12, 4));
}

static void scopes(void)
{
    reset(true);
    assert(!sx7a_turing_access(&unit, NULL, 0xf1044800u, 4, true, 3));
    assert(!sx7a_turing_access(&unit, page, 0xf1044800u, 1, true, 3));
    assert(!sx7a_turing_access(&unit, page, 0xf1044800u, 4, true, 4));
    assert(!unit.prefix);
    prepare(1);
    submit(1, 0x30c);
    silent(1, 35);
    assert(!unit.submitted);
    submit(1, 0x304);
    silent(1, 31);
    assert(!access_word(0, 0x25c, false));
    silent(1, 35);
    assert(page[4203] == TURING_INTERRUPTED);
    for (unsigned n = 0; n < 9; n++) {
        reset(true);
        if (n) {
            prepare(2);
        }
        if (n == 2) {
            prepare(0);
        } else if (n == 3) {
            page[SX7A_TURING_LOAD + 2] = 0;
        } else if (n == 4) {
            sx7_put(page, SX7A_TURING_TABLE, 4, 1);
        }
        if (n != 6) {
            request(n == 7 ? 2 : 3);
        }
        if (n == 8) {
            request(3);
        }
        submit(3, 0x308);
        if (n >= 6) {
            assert(page[SX7A_TURING_ORIGINS] == (n == 6 ? 0 : n == 7 ? 3 : 5));
        }
        if (n == 1) {
            page[SX7A_TURING_RETURN]++;
        } else if (n == 5) {
            assert(!access_word(3, 0x3e0, false));
        }
        silent(3, 42);
        assert(!access_word(3, 0x25c, true));
        assert(!access_word(3, 0x3e8, true));
        assert(!page[4202]);
    }
}

static void classify(void)
{
    reset(false);
    sx7a_turing_otp(&unit, NULL, 0);
    sx7a_turing_otp(&unit, page, 4);
    request(0);
    page[SX7A_TURING_PREPARE]++;
    request(0);
    page[SX7A_TURING_LOAD]++;
    request(1);
    page[SX7A_TURING_INPUT + 2]++;
    request(2);
    submit(2, 0x308);
    request(3);
    page[SX7A_TURING_RETURN]++;
    request(0);
    assert(sx7_get(page, SX7A_TURING_OTP, 4) == 2);
    for (unsigned i = 1; i <= 4; i++) {
        assert(sx7_get(page, SX7A_TURING_OTP + 4 * i, 4) == 1);
    }
    assert(SX7A_TURING_ORIGINS + SX7A_TURING_LIMIT <= SX7_OTP_COUNT);
}

/* Without a runtime marker table no attempt can ever qualify for an event. */
static void untabled(void)
{
    unsigned saved[4];
    memcpy(saved, sx7a_turing_offset, sizeof(saved));
    memset(sx7a_turing_offset, 0, sizeof(saved));
    assert(!sx7a_turing_processing(page, 1));
    memcpy(sx7a_turing_offset, saved, sizeof(saved));
}

int main(void)
{
    untabled();
    classify();
    passive();
    timing();
    scopes();
    return 0;
}
