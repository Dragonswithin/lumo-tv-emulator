/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Clocks of the display and AV cores: the rate of CP0 Count, the periodic
 * peripheral timer and the interrupt controller inputs of both. Each timer
 * has one pending bit regardless of how many periods elapsed before the
 * CPU serviced it. hardware/lumo-media.c owns the free-running counter
 * beside the timer and calls every function here under the device lock.
 *
 * On SX7A each firmware runs its scheduler from CP0 Compare and hangs
 * driver callbacks on the periodic timer. The two need separate inputs:
 * the AV firmware extends its 200 MHz playback clock from a timer callback,
 * and that clock jumps back after 21.5 s if the callback never runs. */
#ifndef LUMO_MEDIA_TIMER_H
#define LUMO_MEDIA_TIMER_H

#ifdef LUMO_SX7A_488
#include "lumo-clock.h"
#endif

#ifdef LUMO_SX7A_488
#define MEDIA_AV_TIMER    28u
#define MEDIA_AV_COMPARE  1u
/* Select for the display core's clock. The loader writes it before it
 * releases the core. The display firmware converts Compare to milliseconds
 * with the rates below. */
#define SX7A_DISPLAY_CLOCK 0x1500e938u

/* CP0 Count advances at half of this rate. No select is known for the AV
 * core. Its firmware uses 3,500,000 counts for a 10 ms scheduler tick. */
static inline uint32_t media_core_hz(const SX7Media *s)
{
    if (!s->display) {
        return 700000000;
    }
    switch (sx7_get(s->registers, SX7A_DISPLAY_CLOCK, 4) & 11) {
    case 2: return 648000000;
    case 8: return 500000000;
    case 9: return 576000000;
    default: return 333000000;
    }
}
#else
#define MEDIA_AV_TIMER 1u
#endif

static inline unsigned media_timer_input(const SX7Media *s)
{
    return s->display ? 18 : MEDIA_AV_TIMER;
}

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

#ifdef LUMO_SX7A_488
static inline int64_t media_timer_deadline(SX7Media *s, int64_t now)
{
    int64_t wake = sx7a_after_ns(now, SX7A_POLL_NS);
    /* Pending and very short periods already coalesce into one bit.
     * Don't turn a minimum reload into a 5 ns host timer. */
    int64_t next = sx7a_earlier(now, wake, s->next);
    return next < wake && !s->timer_pending && media_period(s) >= SX7A_POLL_NS
           ? next : wake;
}
#endif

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
#ifdef LUMO_SX7A_488
    /* Strobe only the lanes supplied by this write. */
    value <<= (reg & 3u) * 8;
    reg &= ~3u;
#endif
    if (s->timer_pending &&
        ((reg == s->timer_base + 0x18 && (value & (s->display ? 1u : 2u))) ||
         (reg == s->intc + 0x124 && (value & (1u << media_timer_input(s)))))) {
        s->timer_pending = false;
        media_count(s, MEDIA_TIMER_CLEARS);
        return true;
    }
    return false;
}

#endif
