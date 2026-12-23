/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Order between an ARM core that interrupts another and the one that it
 * interrupts (hardware/lumo-wakeup.h), with stand-ins for the QEMU calls.
 * A script of masked and unmasked senders runs while the woken core waits,
 * on a clock that each step moves on. The generated HDMI check measures
 * the same rule with real cores (demo/sx7a_boot_events.S). */
#define _GNU_SOURCE
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#define qatomic_read(p) (*(p))
#define qatomic_or(p, v) (*(p) |= (v))
#define ctz32 __builtin_ctz
#define PSTATE_I 0x80u
#define ARM_CPU_IRQ 0
#define EXCP_IRQ 5
#define g_new0(type, n) ((type *)calloc(n, sizeof(type)))
#define DEVICE(cs) (cs)
#define CPU(cpu) (cpu)
#define ARM_CPU(cs) (cs)

typedef struct { uint64_t daif; } CPUARMState;
typedef struct {
    int cpu_index, exception_index;
    uint32_t halted;
    bool has_waiter;
    CPUARMState env;
} CPUState;
typedef CPUState ARMCPU;
typedef struct { int core, level; } *qemu_irq;
typedef struct SysBusDevice SysBusDevice;
typedef void (*Handler)(void *opaque, int n, int level);
typedef void (*Hook)(ARMCPU *cpu, void *opaque);

static CPUState cores[4], *current_cpu;
static qemu_irq inputs[4], outputs[4];
static Handler handler;
static Hook hooks[4];
static void *board;
static bool locked = true;
static int64_t now;
static unsigned naps;
static void (*step)(void);

static uint32_t qatomic_xchg(uint32_t *p, uint32_t value)
{
    uint32_t old = *p;
    *p = value;
    return old;
}

static CPUARMState *cpu_env(CPUState *cs) { return &cs->env; }
static CPUState *qemu_get_cpu(int n) { return &cores[n]; }
static int64_t get_clock(void) { return now; }
static void qemu_set_irq(qemu_irq line, int level) { line->level = level; }

static void bql_lock(void)
{
    assert(!locked);
    locked = true;
}

static void bql_unlock(void)
{
    assert(locked);
    locked = false;
}

static void pass(int64_t ns)
{
    assert(!locked);                    /* the sender may need it */
    now += ns;
    if (step) {
        step();
    }
}

static void cpu_relax(void) { pass(100); }

static void g_usleep(unsigned us)
{
    naps++;
    pass(1000 * us);
}

static qemu_irq qdev_get_gpio_in(CPUState *cs, int n)
{
    assert(n == ARM_CPU_IRQ);
    return inputs[cs->cpu_index];
}

static qemu_irq *qemu_allocate_irqs(Handler h, void *opaque, unsigned n)
{
    assert(n == 4);
    handler = h;
    board = opaque;
    return outputs;
}

static void sysbus_connect_irq(SysBusDevice *cluster, unsigned n, qemu_irq line)
{
    assert(!cluster && line == outputs[n]);
}

static void arm_register_pre_el_change_hook(ARMCPU *cpu, Hook hook, void *opaque)
{
    assert(opaque == board);
    hooks[cpu->cpu_index] = hook;
}

#include "../hardware/lumo-wakeup.h"

/* Core sender changes the interrupt controller. NULL is a device. */
static void raise_line(CPUState *sender, int core, int level)
{
    current_cpu = sender;
    handler(board, core, level);
    assert(inputs[core]->level == level);
}

/* Returns how long core n waits before it enters the handler. */
static int64_t enter(int n, int exception)
{
    int64_t start = now;
    naps = 0;
    cores[n].exception_index = exception;
    hooks[n](&cores[n], board);
    assert(locked);
    return now - start;
}

static int64_t leave_at;

static void leave(void)
{
    if (now >= leave_at) {
        cores[1].env.daif = 0;
    }
}

static void leave_in_turn(void)
{
    if (now >= leave_at) {
        cores[1].env.daif = 0;
    }
    if (now >= leave_at + 300000) {
        cores[2].env.daif = 0;
    }
}

static void fall_asleep(void)
{
    if (now >= leave_at) {
        cores[1].halted = 1;
    }
}

static void stop_everyone(void)
{
    if (now >= leave_at) {
        cores[0].has_waiter = true;
    }
}

int main(void)
{
    for (int i = 0; i < 4; i++) {
        cores[i].cpu_index = i;
        inputs[i] = calloc(1, sizeof *inputs[i]);
        outputs[i] = calloc(1, sizeof *outputs[i]);
    }
    wakeup_connect(NULL, 4);

    /* Nobody to wait for: a device, a sender that is not masked or
     * asleep, a line that goes down and the core itself. */
    raise_line(NULL, 0, 1);
    assert(!enter(0, EXCP_IRQ));
    raise_line(&cores[1], 0, 1);
    assert(!enter(0, EXCP_IRQ));
    cores[1].env.daif = 0x40;           /* only FIQ masked */
    raise_line(&cores[1], 0, 1);
    assert(!enter(0, EXCP_IRQ));
    cores[1].env.daif = PSTATE_I;
    raise_line(&cores[1], 0, 0);
    assert(!enter(0, EXCP_IRQ));
    cores[1].halted = 1;
    raise_line(&cores[1], 0, 1);
    cores[1].halted = 0;
    assert(!enter(0, EXCP_IRQ));
    cores[0].env.daif = PSTATE_I;
    raise_line(&cores[0], 0, 1);
    cores[0].env.daif = 0;
    assert(!enter(0, EXCP_IRQ));

    /* A sender that runs is done within a few microseconds. */
    step = leave;
    leave_at = now + 2000;
    raise_line(&cores[1], 0, 1);
    assert(!enter(1, EXCP_IRQ) && !enter(0, 2));    /* another core, another exception */
    assert(enter(0, EXCP_IRQ) == 2000 && !naps);
    assert(!enter(0, EXCP_IRQ));

    /* Each core waits for its own senders only. */
    cores[1].env.daif = PSTATE_I;
    leave_at = now + 2000;
    raise_line(&cores[1], 3, 1);
    assert(!enter(0, EXCP_IRQ) && !enter(2, EXCP_IRQ));
    assert(enter(3, EXCP_IRQ) == 2000);

    /* One that the host has stopped takes longer. Let it have the CPU. */
    cores[1].env.daif = PSTATE_I;
    leave_at = now + 5000000;
    raise_line(&cores[1], 0, 1);
    int64_t waited = enter(0, EXCP_IRQ);
    assert(waited >= 5000000 && waited < 5100000 && naps > 100);

    /* Two senders, the second one on a line that is up already. The first
     * of them leaves last. */
    cores[1].env.daif = cores[2].env.daif = PSTATE_I;
    step = leave_in_turn;
    leave_at = now + 100000;
    raise_line(&cores[2], 0, 1);
    raise_line(&cores[1], 0, 1);
    waited = enter(0, EXCP_IRQ);
    assert(waited >= 400000 && waited < 500000);

    /* The sender sleeps, or another core waits for this one to stop. */
    cores[1].env.daif = PSTATE_I;
    step = fall_asleep;
    leave_at = now + 1000;
    raise_line(&cores[1], 0, 1);
    assert(enter(0, EXCP_IRQ) == 1000);
    cores[1].halted = 0;
    step = stop_everyone;
    leave_at = now + 1000;
    raise_line(&cores[1], 0, 1);
    assert(enter(0, EXCP_IRQ) == 1000);
    cores[0].has_waiter = false;

    /* A sender that stays masked holds nobody up for good. */
    step = NULL;
    raise_line(&cores[1], 0, 1);
    waited = enter(0, EXCP_IRQ);
    assert(waited >= WAKEUP_LIMIT_NS && waited < WAKEUP_LIMIT_NS + 100000);
    assert(!enter(0, EXCP_IRQ));
    return 0;
}
