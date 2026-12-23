/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Register and mailbox observations with no QEMU or guest files. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    bool display, timer_pending;
    uint32_t timer_base, intc;
    uint64_t next;
    uint8_t *video, *registers;
    uint16_t avbank[65536];
} SX7Media;

static uint8_t counters[0x6700], cells[0x4100], clock_select[4];

static uint8_t *location(uint8_t *base, uint32_t reg, unsigned size)
{
    assert(size == 4 && !(reg & 3));
    if (base == counters) {
        assert(reg >= 0x6600 && reg <= sizeof(counters) - 4);
        return counters + reg;
    }
    if (reg == 0x1500e938) {
        return clock_select; /* read through the register file like the rest */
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
#include "../hardware/lumo-media-timer.h"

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

static void check_timer(SX7Media *s)
{
    unsigned base = media_base(s);
    s->timer_base = s->display ? 0x19480000 : 0x10011000;
    s->intc = s->display ? 0x19e80000 : 0x10010000;
    uint32_t reload = media_reload(s);
    uint32_t status = s->timer_base + 0x18;
    uint32_t flag = s->display ? 1 : 2;
    uint32_t source = 1u << media_timer_input(s);
    uint32_t ticks = s->display ? 1000000 : 2000000;
    const uint64_t period = 10000000;
    sx7_put(cells, reload, 4, ticks);
    sx7_put(cells, reload + 8, 4, 0);
    media_timer_program(s, 5);
    assert(!s->next && !media_timer_tick(s, period));
    sx7_put(cells, reload + 8, 4, 1);
    media_timer_program(s, 5);
    assert(s->next == 5 + period);
#ifdef LUMO_SX7A_488
    assert(media_timer_deadline(s, 5) == 5 + SX7A_POLL_NS);
    assert(media_timer_deadline(s, period) == 5 + period);
#endif
    assert(!media_timer_tick(s, 4 + period));
    assert(media_timer_tick(s, 5 + period + 186042));
    assert(s->timer_pending && s->next == 5 + 2 * period);
#ifdef LUMO_SX7A_488
    assert(media_timer_deadline(s, 2 * period) == 2 * period + SX7A_POLL_NS);
#endif
    assert(!media_timer_ack(s, status, 3 ^ flag));
    assert(!media_timer_ack(s, s->intc + 0x124, ~source));
    assert(!media_timer_tick(s, 5 + 6 * period + 7));
    assert(s->next == 5 + 7 * period);
    assert(media_timer_ack(s, s->intc + 0x124, source));
    assert(!media_timer_ack(s, status, flag));
    assert(media_timer_tick(s, 5 + 9 * period));
    assert(!media_timer_tick(s, 5 + 9 * period));
    assert(s->next == 5 + 10 * period);
    assert(sx7_get(counters, base + MEDIA_TIMERS, 4) == 9);
    assert(sx7_get(counters, base + MEDIA_COALESCED, 4) == 7);
    assert(sx7_get(counters, base + MEDIA_TIMER_CLEARS, 4) == 1);
    sx7_put(cells, reload + 8, 4, 0);
    media_timer_program(s, 6 + 9 * period);
    assert(!s->next && s->timer_pending);
    assert(media_timer_ack(s, status, flag));
    assert(!media_timer_tick(s, 11 * period));
    assert(sx7_get(counters, base + MEDIA_TIMER_CLEARS, 4) == 2);

    sx7_put(cells, reload, 4, 0);
    sx7_put(cells, reload + 8, 4, 1);
    media_timer_program(s, 0);
    assert(!s->next && !media_timer_tick(s, period));
    sx7_put(cells, reload, 4, 1);
    assert(!media_timer_tick(s, period));
    assert(s->next == period + (s->display ? 10 : 5));
#ifdef LUMO_SX7A_488
    assert(media_timer_deadline(s, period) == period + SX7A_POLL_NS);
    assert(media_timer_deadline(s, INT64_MAX - 1) == INT64_MAX);
#endif
    assert(media_timer_tick(s, INT64_MAX));
    assert(s->next > INT64_MAX && !media_timer_tick(s, INT64_MAX));
#ifdef LUMO_SX7A_488
    /* The low interrupt word places the display timer in byte 2,
     * the AV timer in byte 3. Ignore every neighboring byte. */
    unsigned lane = s->display ? 2 : 3;
    for (unsigned i = 0; i < 4; ++i) {
        if (i != lane) {
            assert(!media_timer_ack(s, s->intc + 0x124 + i, 0xff));
        }
    }
    assert(s->timer_pending);
    assert(media_timer_ack(s, s->intc + 0x124 + lane, source >> (lane * 8)));
    assert(!s->timer_pending && !media_timer_ack(s, status, flag));
#else
    assert(media_timer_ack(s, status, flag));
#endif
    sx7_put(cells, reload, 4, UINT32_MAX);
    media_timer_program(s, 1);
    assert(s->next == 1 + (uint64_t)UINT32_MAX * (s->display ? 10 : 5));
}

#ifdef LUMO_SX7A_488
/* A tick is Compare in counts of half the core clock. The AV scheduler
 * needs 10 ms from 3,500,000. The display firmware works out its own. */
static void check_clock(SX7Media *s)
{
    const uint32_t rates[][2] = {{0, 333}, {1, 333}, {2, 648}, {8, 500}, {9, 576}, {13, 576}, {10, 333}};
    s->display = false;
    assert(media_core_hz(s) / 2 / 100 == 3500000);
    assert(media_timer_input(s) == 28 && MEDIA_AV_COMPARE == 1);
    s->display = true;
    assert(media_timer_input(s) == 18);
    for (unsigned i = 0; i < sizeof(rates) / sizeof(*rates); ++i) {
        sx7_put(clock_select, SX7A_DISPLAY_CLOCK, 4, rates[i][0]);
        assert(media_core_hz(s) == rates[i][1] * 1000000u);
    }
    s->display = false;
}
#endif

int main(void)
{
    SX7Media s = { .registers = cells, .video = counters };
#ifdef LUMO_SX7A_488
    check_clock(&s);
#endif
    check_inbox(&s);
    check_timer(&s);
    s.display = true;
    check_inbox(&s);
    check_timer(&s);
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
