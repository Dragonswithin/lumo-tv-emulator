/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The ARM's 200 MHz peripheral timer of the M60-D1, on IRQ 57. Independent of
 * the Cortex-A9 private timers on IRQ 29 and of the C52 controller clock.
 *
 * Offset 0xc holds the period in ticks. In 0x14, bit 0 starts the timer from
 * the moment of the write and bit 1 makes it repeat. A one in bit 1 of 0x18
 * clears the pending event, and one in bit 1 of 0x1c hides it.
 *
 * lumo-sx7.c keeps the state in SX7 and passes on every access. tick() is the
 * callback of the one QEMU timer behind it. All of it holds the device lock
 * and uses virtual nanoseconds. Events that nobody cleared merge into one,
 * and a late callback does not move the next one. */
#ifndef LUMO_ARM_TIMER_H
#define LUMO_ARM_TIMER_H

static void arm_timer_level(SX7 *s)
{
    qemu_set_irq(s->irq[CLOCK_IRQ], (s->pending & ~s->masked & 2) != 0);
}

/* The virtual clock is signed. A deadline beyond its maximum can
 * never be reached. Zero denotes a disarmed timer. */
static void arm_timer_schedule(SX7 *s, int64_t now, int64_t delay)
{
    if (delay && now <= INT64_MAX - delay) {
        s->tick_due = now + delay;
        timer_mod(s->tick, s->tick_due);
    } else {
        s->tick_due = 0;
        timer_del(s->tick);
    }
}

/* An MMIO access can precede the callback for an elapsed interval.
 * Latch one pending bit, then skip directly to the next future edge.
 * Preserve the programmed phase even if a previous IRQ is still high. */
static void arm_timer_sync(SX7 *s, int64_t now)
{
    if (s->tick_due && now >= s->tick_due) {
        int64_t delay = 0;
        if ((s->mode & 3) == 3 && s->reload) {
            int64_t period = (int64_t)s->reload * NS_PER_TICK;
            delay = period - (now - s->tick_due) % period;
        }
        arm_timer_schedule(s, now, delay);
        s->pending |= 2;
        arm_timer_level(s);
    }
}

static void tick(void *opaque)
{
    arm_timer_sync(opaque, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/* The ARM bus supplies aligned 1, 2 or 4 byte accesses. Writes to
 * adjacent lanes must not acknowledge, restart or mask this channel. */
static void arm_timer_write(SX7 *s, uint32_t off, uint32_t value, unsigned size)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    arm_timer_sync(s, now);
    if ((off & ~3u) == 0xc) {
        unsigned shift = (off & 3) * 8;
        uint32_t mask = (UINT32_MAX >> (32 - size * 8)) << shift;
        s->reload = (s->reload & ~mask) | ((value << shift) & mask);
    } else if (off == 0x14) {
        s->mode = value;
        arm_timer_schedule(s, now, (value & 1) ? (int64_t)s->reload * NS_PER_TICK : 0);
    } else if (off == 0x18) {
        s->pending &= ~value;
        arm_timer_level(s);
    } else if (off == 0x1c) {
        s->masked = value;
        arm_timer_level(s);
    }
}

#endif
