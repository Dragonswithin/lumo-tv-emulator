/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Periodic display and AV interrupts. Each timer has one pending bit
 * regardless of how many periods elapsed before the CPU serviced it. */
#ifndef LUMO_MEDIA_TIMER_H
#define LUMO_MEDIA_TIMER_H

static uint32_t media_reload(const SX7Media *s)
{
    return s->timer_base + (s->display ? 0 : 12);
}

static uint64_t media_period(SX7Media *s)
{
    uint32_t base = media_reload(s);
    if (!(sx7_get(s->registers, base + 8, 4) & 1)) {
        return 0;
    }
    return (uint64_t)sx7_get(s->registers, base, 4) * (s->display ? 10 : 5);
}

/* A load or control write starts a new interval. Disabling the timer
 * stops future events without acknowledging an existing one. */
static void media_timer_program(SX7Media *s, uint64_t now)
{
    uint64_t period = media_period(s);
    s->next = period ? now + period : 0;
}

static bool media_timer_tick(SX7Media *s, uint64_t now)
{
    if (now < s->next) {
        return false;
    }
    uint64_t period = media_period(s);
    if (!period || !s->next) {
        /* Also handle an enable written by another bus master. */
        s->next = period ? now + period : 0;
        return false;
    }
    /* Keep the original phase when the host is late. Advance in one
     * step even for a very short period. QEMU virtual time is signed
     * and nonnegative, so the next deadline fits in uint64_t. */
    uint64_t elapsed = (now - s->next) / period + 1;
    bool raised = !s->timer_pending;
    s->next += elapsed * period;
    s->timer_pending = true;
    media_add(s, MEDIA_TIMERS, elapsed);
    if (elapsed > raised) {
        media_add(s, MEDIA_COALESCED, elapsed - raised);
    }
    return raised;
}

static bool media_timer_ack(SX7Media *s, uint32_t reg, uint32_t value)
{
    if (s->timer_pending &&
        ((reg == s->timer_base + 0x18 && (value & (s->display ? 1u : 2u))) ||
         (reg == s->intc + 0x124 && (value & (1u << (s->display ? 18 : 1)))))) {
        s->timer_pending = false;
        media_count(s, MEDIA_TIMER_CLEARS);
        return true;
    }
    return false;
}

#endif
