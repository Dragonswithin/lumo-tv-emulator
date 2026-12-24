/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the M60-D1's controller does to the main board, recorded for the host:
 * supply drops, resets, starts and requests to its watchdog.
 *
 * lumo-8052.h calls sample(), which finds the events in the supply and reset
 * pins, and record(), which stores them with the controller's tick.
 * native/controller.cpp calls pace() to store how far the simulation lags
 * behind its deadline. The report is part of SX7Link (lumo-link.h) and only
 * written here. Its sequence number is odd during a change.
 * sim/sx7_controller.py reads it. Nothing here changes a pin, a timer or the
 * watchdog. */
#ifndef LUMO_POWER_H
#define LUMO_POWER_H

#include "lumo-link.h"

struct SX7C52Power {
    enum { SUPPLY_FELL = 1, RESET_ASSERTED = 2, START = 4, WATCHDOG = 8 };
    bool running = true;
    int rail = -1, line = -1;
    unsigned settled = 0;

    unsigned sample(int supply, int released)
    {
        unsigned event = 0;
        if (running) {
            if (rail == 1 && !supply) {
                event |= SUPPLY_FELL;
            }
            if (line == 1 && !released) {
                event |= RESET_ASSERTED;
            }
            if (event) {
                running = false;
                settled = 0;
            }
        } else if (!supply || !released) {
            settled = 0;
        } else if (++settled == 200000) {
            running = true;
            event = START;
        }
        rail = supply;
        line = released;
        return event;
    }

    /* Sample before sleeping, after any debugger pause has been
     * excluded from the deadline. Never adjust ticks or watchdogs. */
    static void pace(SX7Link *link, uint64_t now, uint64_t due, unsigned divisor)
    {
        auto &p = link->pacing;
        if (link->power.starts != link->power.stops) {
            return;
        }
        uint64_t ms = now > due ? (now - due) / (1000000u * divisor) : 0;
        uint32_t lag = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
        auto &delay = link->delay;
        uint64_t lost = __atomic_load_n(&link->sync.lost, __ATOMIC_RELAXED);
        uint64_t total = (lost - delay.start_ns) / (1000000u * divisor);
        uint32_t elapsed = total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
        if (p.layout && p.lag_ms == lag && delay.running_ms == elapsed) {
            return;
        }
        __atomic_add_fetch(&link->power.sequence, 1, __ATOMIC_ACQ_REL);
        p.layout = 1;
        p.lag_ms = lag;
        delay.layout = 1;
        delay.running_ms = elapsed;
        if (p.peak_ms < lag) {
            p.peak_ms = lag;
        }
        __atomic_add_fetch(&link->power.sequence, 1, __ATOMIC_RELEASE);
    }

    static void record(SX7Link *link, unsigned event, uint64_t ticks, uint8_t seconds = 25)
    {
        auto &power = link->power;
        auto &intervals = link->intervals;
        /* Publish an even sequence only after the counters and event times
         * agree. No mailbox contents or pin histories cross this interface. */
        __atomic_add_fetch(&power.sequence, 1, __ATOMIC_ACQ_REL);
        power.request_layout = 1;
        intervals.layout = 1;
        if (event == WATCHDOG && seconds != 25) {
            if (power.starts == power.stops) {
                auto &item = intervals.running;
                if (!item.count) {
                    item.first_at = ticks;
                    item.first_seconds = seconds;
                }
                ++item.count;
                item.last_at = ticks;
                item.last_seconds = seconds;
            }
        } else if (event == WATCHDOG) {
            /* The mailbox count survives standby. Only a request while
             * running belongs to the current main processor interval. */
            if (power.starts == power.stops) {
                if (!power.requests) {
                    power.first_request_at = ticks;
                }
                ++power.requests;
                power.watchdog_at = ticks;
            }
            __atomic_add_fetch(&link->watchdog_requests, 1, __ATOMIC_RELEASE);
        } else if (event == START) {
            intervals.running = {};
            link->pacing.lag_ms = link->pacing.peak_ms = 0;
            link->delay.running_ms = 0;
            link->delay.start_ns = __atomic_load_n(&link->sync.lost, __ATOMIC_RELAXED);
            power.started_at = ticks;
            power.watchdog_at = 0;
            power.requests = 0;
            power.first_request_at = 0;
            power.starts = __atomic_add_fetch(&link->releases, 1, __ATOMIC_RELEASE);
        } else {
            intervals.stopped = intervals.running;
            link->pacing.stopped_peak_ms = link->pacing.peak_ms;
            link->delay.stopped_ms = link->delay.running_ms;
            power.stop_signal = event;
            power.stopped_at = ticks;
            power.watchdog_before_stop = power.watchdog_at;
            power.requests_before_stop = power.requests;
            power.first_before_stop = power.first_request_at;
            power.stops = __atomic_add_fetch(&link->power_offs, 1, __ATOMIC_RELEASE);
        }
        __atomic_add_fetch(&power.sequence, 1, __ATOMIC_RELEASE);
    }
};

#endif
