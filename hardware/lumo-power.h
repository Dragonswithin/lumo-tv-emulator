/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Observe the existing 488 controller edges. Only the C52 writes this report. */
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

    static void record(SX7Link *link, unsigned event, uint64_t ticks)
    {
        auto &power = link->power;
        /* Publish an even sequence only after the counters and event times
         * agree. No mailbox contents or pin histories cross this interface. */
        __atomic_add_fetch(&power.sequence, 1, __ATOMIC_ACQ_REL);
        power.request_layout = 1;
        if (event == WATCHDOG) {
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
            power.started_at = ticks;
            power.watchdog_at = 0;
            power.requests = 0;
            power.first_request_at = 0;
            power.starts = __atomic_add_fetch(&link->releases, 1, __ATOMIC_RELEASE);
        } else {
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
