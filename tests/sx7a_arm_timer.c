/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks hardware/lumo-arm-timer.h, the ARM's 200 MHz peripheral timer.
 *
 * Stands in for QEMU's virtual clock, its one timer and the interrupt line,
 * then checks that late callbacks keep the period's phase, that masking
 * hides an event without losing it, that only writing a one clears it, that
 * a new period starts from the write, and that zero, long and overflowing
 * deadlines disarm the timer. */
#include <assert.h>
#include <stdint.h>

#define CLOCK_IRQ (57 - 32)
#define NS_PER_TICK 5

typedef struct {
    int64_t *tick;
    int64_t tick_due;
    uint32_t mode, reload, pending, masked;
    unsigned irq[160];
} SX7;

enum { QEMU_CLOCK_VIRTUAL };
static int64_t now, scheduled;
static unsigned pin, rises;

static int64_t qemu_clock_get_ns(unsigned clock)
{
    assert(clock == QEMU_CLOCK_VIRTUAL);
    return now;
}

static void qemu_set_irq(unsigned line, unsigned level)
{
    assert(line == 57 && level <= 1);
    rises += level && !pin;
    pin = level;
}

static void timer_mod(int64_t *timer, int64_t due)
{
    assert(timer == &scheduled && due > now);
    *timer = due;
}

static void timer_del(int64_t *timer)
{
    assert(timer == &scheduled);
    *timer = 0;
}

#include "../hardware/lumo-arm-timer.h"

int main(void)
{
    SX7 s = {.tick = &scheduled};
    s.irq[CLOCK_IRQ] = 57;
    const int64_t period = 10000000;
    arm_timer_write(&s, 0xc, 2000000, 4);
    arm_timer_write(&s, 0x14, 3, 4);
    assert(scheduled == period);

    /* A slow callback on every interval used to move the phase by
     * 200 ms after these 1,000 ticks. */
    for (int i = 1; i <= 1000; i++) {
        now = i * period + 200000;
        tick(&s);
        assert(scheduled == (i + 1) * period && s.pending == 2 && pin);
        arm_timer_write(&s, 0x18, 2, 1);
        assert(!s.pending && !pin);
    }
    assert(rises == 1000);

    /* Coalesce elapsed periods while masked. Unmasking must expose
     * even a stopped timer's pending event. Only a W1C releases it. */
    arm_timer_write(&s, 0x1c, 2, 1);
    now = 200000 * period - 1;
    arm_timer_sync(&s, now);
    assert(s.pending == 2 && !pin && scheduled == now + 1);
    ++now;
    arm_timer_write(&s, 0x14, 0, 1);
    assert(!scheduled && s.pending && !pin);
    arm_timer_write(&s, 0x1c, 0, 1);
    assert(pin && rises == 1001);
    arm_timer_write(&s, 0x1c, 2, 1);
    arm_timer_write(&s, 0x1d, 0, 1);
    assert(!pin);
    arm_timer_write(&s, 0x1c, 1, 4);
    arm_timer_write(&s, 0x18, 1, 4);
    arm_timer_write(&s, 0x19, 2, 1);
    assert(pin && rises == 1002);
    arm_timer_write(&s, 0x18, 2, 2);
    assert(!pin && !s.pending);

    /* Reprogram on an exact edge before the timer callback. The old
     * event is visible and the new one-shot has its own deadline. */
    arm_timer_write(&s, 0x14, 3, 4);
    now += period;
    arm_timer_write(&s, 0xc, 1, 2);
    arm_timer_write(&s, 0xe, 0, 2);
    arm_timer_write(&s, 0x14, 1, 4);
    assert(s.reload == 1 && scheduled == now + 5 && pin);
    arm_timer_write(&s, 0x18, 2, 4);
    now += 4;
    arm_timer_write(&s, 0x15, 0, 1);
    assert(!pin && scheduled == now + 1);
    ++now;
    tick(&s);
    assert(pin && !scheduled);
    arm_timer_write(&s, 0x18, 2, 4);
    tick(&s);
    assert(!pin && !s.pending);

    /* Zero stops, long jumps retain one interrupt, no signed overflow. */
    arm_timer_write(&s, 0xc, 0, 4);
    arm_timer_write(&s, 0x14, 3, 4);
    assert(!scheduled);
    arm_timer_write(&s, 0xc, 1, 1);
    arm_timer_write(&s, 0x14, 3, 4);
    now = INT64_MAX;
    tick(&s);
    assert(pin && !scheduled);
    arm_timer_write(&s, 0xc, UINT32_MAX, 4);
    arm_timer_write(&s, 0x14, 3, 4);
    assert(!scheduled);
    return 0;
}
