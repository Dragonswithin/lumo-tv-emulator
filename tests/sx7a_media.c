/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Register and mailbox observations with no QEMU or guest files. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    bool display;
    uint8_t *video, *registers;
    uint16_t avbank[65536];
} SX7Media;

static uint8_t counters[0x6700], cells[0x4100];

static uint8_t *location(uint8_t *base, uint32_t reg, unsigned size)
{
    assert(size == 4 && !(reg & 3));
    if (base == counters) {
        assert(reg >= 0x6600 && reg <= sizeof(counters) - 4);
        return counters + reg;
    }
    assert(base == cells && (reg & 0xffff) <= sizeof(cells) - 4);
    return cells + (reg & 0xffff);
}

static uint32_t sx7_get(uint8_t *base, uint32_t reg, unsigned size)
{
    uint32_t word;
    memcpy(&word, location(base, reg, size), size);
    return word;
}

static void sx7_put(uint8_t *base, uint32_t reg, unsigned size, uint32_t word)
{
    memcpy(location(base, reg, size), &word, size);
}

#include "../hardware/lumo-media-stats.h"

static void write_reg(SX7Media *s, unsigned offset, uint32_t word)
{
    av_access(s, AV_PORT + offset, 4, true, &word);
    sx7_put(s->registers, AV_PORT + offset, 4, word);
}

static uint32_t read_reg(SX7Media *s, unsigned offset)
{
    uint32_t word = sx7_get(s->registers, AV_PORT + offset, 4);
    av_access(s, AV_PORT + offset, 4, false, &word);
    return word;
}

static void check_inbox(SX7Media *s)
{
    unsigned base = media_base(s);
    uint32_t inbox = media_inbox(s);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned addr = inbox + 4 * i;
        uint32_t payload = 0x80000042;
        sx7_put(cells, addr, 4, payload);
        media_message(s, addr, 1, false, payload);
        media_message(s, addr + 1, 4, false, payload);
        media_message(s, addr, 4, true, payload);
        media_message(s, addr, 4, false, payload);
        media_message(s, addr, 4, true, 0);
        assert(sx7_get(cells, addr, 4) == payload);
        sx7_put(cells, addr, 4, 0);
        media_message(s, addr, 4, true, 0);
    }
    media_message(s, inbox - 4, 4, false, 0xffffffff);
    media_message(s, inbox + 16, 4, false, 0xffffffff);
    assert(sx7_get(counters, base + MEDIA_READS, 4) == 4);
    assert(sx7_get(counters, base + MEDIA_CLEARS, 4) == 4);
}

int main(void)
{
    SX7Media s = { .registers = cells, .video = counters };
    check_inbox(&s);
    s.display = true;
    check_inbox(&s);
    write_reg(&s, 4, 0xffffffff);
    assert(!s.avbank[65535]);
    s.display = false;
    for (unsigned i = 0; i < 3; ++i) {
        write_reg(&s, 4 + 8 * i, ((i + 1) << 16) | (0x42 + i));
    }
    for (unsigned i = 0; i < 3; ++i) {
        write_reg(&s, 8 + 8 * i, 0xffff0000);
        write_reg(&s, 8 + 8 * i, ((i + 1) % 3 + 1) << 16);
    }
    assert(read_reg(&s, 0) == 0x124);
    for (unsigned i = 0; i < 3; ++i) {
        unsigned p = (i + 1) % 3;
        uint32_t result = ((p + 1) << 16) | (0x42 + p);
        assert(read_reg(&s, 8 + 8 * i) == result);
        assert(read_reg(&s, 8 + 8 * i) == result);
        unsigned base = SX7_AV_STATS + MEDIA_PORTS + i * 16;
        assert(sx7_get(counters, base, 4) == 1);
        assert(sx7_get(counters, base + 4, 4) == 2);
        assert(sx7_get(counters, base + 8, 4) == 1);
        assert(sx7_get(counters, base + 12, 4) == 1);
    }
    assert(!read_reg(&s, 0));
    s.video = NULL;
    write_reg(&s, 4, 0xffff1234);
    write_reg(&s, 8, 0xffff0000);
    assert(read_reg(&s, 8) == 0xffff1234);
    return 0;
}
