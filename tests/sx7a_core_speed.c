/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks the schedule of the optional speed limit against work of a known
 * length: a fast PC is held to the TV's pace, time that a core slept or
 * waited elsewhere is not made up for, a slow PC is never held, and a slowed
 * clock stretches all of it. Host times are simulated. */
#include <assert.h>
#include <stdio.h>
#include "../hardware/lumo-core-speed.h"

/* Runs steps that take the PC own ns each. Returns the time that passed. */
static int64_t run(int64_t *until, int64_t *now, unsigned steps, int64_t own, unsigned divisor)
{
    int64_t start = *now;
    for (unsigned i = 0; i < steps; i++) {
        *now += own;
        *until = core_speed_due(*until, *now, divisor);
        *now = *now > *until ? *now : *until;
    }
    return *now - start;
}

int main(void)
{
    const int64_t step = (int64_t)CORE_STEP * CORE_INSTRUCTION_PS / 1000;
    int64_t until = 0, now = 1000000000;
    run(&until, &now, 10, step / 3, 1);
    assert(run(&until, &now, 1000, step / 3, 1) == 1000 * step);
    /* A short delay of the PC is caught up. */
    now += CORE_SLACK / 2;
    assert(run(&until, &now, 1000, step / 3, 1) == 1000 * step - CORE_SLACK / 2);
    /* After a long sleep the core only gets the slack. */
    now += 50000000;
    int64_t took = run(&until, &now, 1000, step / 3, 1);
    assert(took <= 1000 * step && took >= 1000 * step - CORE_SLACK);
    /* A wait with its own price moves the schedule along. */
    until += 700000;
    now += 700000;
    assert(run(&until, &now, 1000, step / 3, 1) == 1000 * step);
    /* A PC that needs longer than the TV runs without a wait. */
    now += 50000000;
    until = 0;
    assert(run(&until, &now, 1000, 2 * step, 1) == 1000 * 2 * step);
    /* Half the clock speed, twice the time. */
    until = now;
    run(&until, &now, 10, step / 3, 2);
    assert(run(&until, &now, 1000, step / 3, 2) == 1000 * 2 * step);
    puts("The ARM cores keep the TV's pace, and no longer than that.");
    return 0;
}
