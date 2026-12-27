/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The optional speed limit of the emulated ARM cores.
 *
 * QEMU runs guest code as fast as the PC can, which is faster than the
 * Cortex-A9 cores of an M60-D1 at 800 MHz. With the limit on, each core
 * counts its instructions (sx7-core-speed.patch) and calls core_speed_step
 * for every CORE_STEP of them, which waits until the TV would have finished
 * them too. The price of an instruction is TV time, so the limit does not
 * depend on the PC, and a slowed clock makes the waits longer.
 *
 * The app sets CORE_SPEED_ON in the host-only page at any time
 * (sim/core_speed.py). core_speed_tick sees it within a mailbox poll and
 * drops all translated code in a pause of every core. The code is then
 * translated with or without the count, so the limit costs nothing while
 * it is off. A restart of the main chip clears the page, and the app sets
 * the word again before the cores start.
 *
 * Time that a core waits elsewhere is not taken for work: lumo-uncached.h
 * reports its waits with core_speed_waited, and a core that slept starts
 * again with at most CORE_SLACK of credit.
 *
 * Every instruction has the same price, fitted to what an M60-D1 needed for
 * its own programs (docs/HARDWARE.md, "Speed of the ARM cores"). Caches,
 * branches and the kind of an instruction are not modelled, and code that
 * QEMU runs slower than the TV stays slow. CORE_LATE counts that. The media
 * processors and the standby controller keep their own pace. */
#ifndef LUMO_CORE_SPEED_H
#define LUMO_CORE_SPEED_H

#include <stdbool.h>
#include <stdint.h>

#define CORE_INSTRUCTION_PS 1600 /* TV time of one instruction, in ps */
#define CORE_STEP  4000          /* instructions between two waits */
#define CORE_SLACK 20000         /* host ns that a late core may catch up */

/* Host-only words in sx7video. The app writes the first, and each core its
 * own three: steps, the ns it waited and the steps that came too late. */
#define CORE_SPEED_PAGE 0xa0000u
#define CORE_SPEED_ON   0u
#define CORE_SPEED_CORE(core) (8u + 32u * (core))
#define CORE_SPEED_CORES 4u
enum { CORE_STEPS, CORE_WAITED, CORE_LATE };

/* The host time at which the TV would have finished one more step. until is
 * that of the step before. */
static inline int64_t core_speed_due(int64_t until, int64_t now, unsigned divisor)
{
    int64_t earliest = now - (int64_t)CORE_SLACK * divisor;
    return (until > earliest ? until : earliest) +
           (int64_t)CORE_STEP * CORE_INSTRUCTION_PS / 1000 * divisor;
}

#ifdef QEMU_OSDEP_H
#include "exec/tb-flush.h"
#include "hw/core/cpu.h"
#include "lumo-clock.h"

static uint8_t *core_speed_page;
static unsigned core_speed_divisor;
static __thread int64_t core_speed_until;

/* This thread's core spent these host ns on something with a price of its own. */
static inline void core_speed_waited(int64_t ns)
{
    core_speed_until += ns;
}

static void core_speed_step(CPUState *cpu)
{
    uint64_t *total = (uint64_t *)(core_speed_page +
                                   CORE_SPEED_CORE(cpu->cpu_index % CORE_SPEED_CORES));
    int64_t start = get_clock(), now = start;
    cpu->neg.instructions_left += CORE_STEP;
    core_speed_until = core_speed_due(core_speed_until, now, core_speed_divisor);
    qatomic_set(&total[CORE_STEPS], total[CORE_STEPS] + 1);
    if (now >= core_speed_until) {
        qatomic_set(&total[CORE_LATE], total[CORE_LATE] + 1);
        return;
    }
    while (now < core_speed_until) {
        now = get_clock();
    }
    qatomic_set(&total[CORE_WAITED], total[CORE_WAITED] + now - start);
}

/* Runs while no core does. */
static void core_speed_switch(CPUState *cpu, run_on_cpu_data on)
{
    cpu_counts_instructions = on.host_int;
    tb_flush__exclusive_or_serial();
}

/* From the device timer, so with the device lock. */
static void core_speed_tick(void)
{
    static bool asked;
    bool on = qatomic_read((uint32_t *)(core_speed_page + CORE_SPEED_ON));
    if (on != asked) {
        asked = on;
        async_safe_run_on_cpu(first_cpu, core_speed_switch, RUN_ON_CPU_HOST_INT(on));
    }
}

/* video is the start of the sx7video page. */
static void core_speed_init(uint8_t *video)
{
    core_speed_page = video + CORE_SPEED_PAGE;
    core_speed_divisor = sx7a_clock_divisor();
    cpu_instructions_counted = core_speed_step;
}
#endif

#endif
