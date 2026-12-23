/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Order between an ARM core that interrupts another and the one that it
 * interrupts.
 *
 * The four cores of the TV run at the same pace. The stock kernel wakes
 * tasks with its own interrupts masked and leaves that section a few dozen
 * instructions after it has interrupted the other core. That core needs
 * thousands to get to the task. Some stock code depends on it. The Fusion
 * module, for example, frees a call record as soon as its caller runs
 * again, while the waking core still has to release a lock inside it.
 *
 * In the emulator every core is a host thread, and the host can stop one
 * for milliseconds anywhere. The late release then hits the next user of
 * the memory. A core later waits for that lock forever with its interrupts
 * masked, and the watchdog resets the board.
 *
 * So a core that raises the interrupt line of another one with its own
 * interrupts masked gets to leave that section first. wakeup_line() stands
 * between the interrupt controller and the cores and notes who it was.
 * wakeup_wait() runs before a core enters its interrupt handler. It waits
 * without the BQL, which the sender may need. The wait ends early when the
 * sender sleeps or another core needs this one to stop, and after
 * WAKEUP_LIMIT_NS of host time at the latest. The guest only sees a later
 * interrupt.
 *
 * hardware/lumo-sx7.c calls wakeup_connect() once. The generated HDMI check
 * measures the order (demo/sx7a_boot_events.S). */
#ifndef LUMO_WAKEUP_H
#define LUMO_WAKEUP_H

#define WAKEUP_CORES    4
#define WAKEUP_SPIN_NS  10000     /* a sender that runs is done by then */
#define WAKEUP_LIMIT_NS 50000000

typedef struct {
    qemu_irq line[WAKEUP_CORES];
    uint32_t senders[WAKEUP_CORES];     /* one bit for each core to wait for */
} SX7Wakeups;

static bool wakeup_masked(CPUState *cs)
{
    return qatomic_read(&cpu_env(cs)->daif) & PSTATE_I && !qatomic_read(&cs->halted);
}

/* The interrupt controller reports the line after every access to it, so a
 * second sender counts too. Devices that work on their own have no core.
 * A core never waits for itself: it takes interrupts only when unmasked. */
static void wakeup_line(void *opaque, int core, int level)
{
    SX7Wakeups *w = opaque;
    if (level && current_cpu && wakeup_masked(current_cpu)) {
        qatomic_or(&w->senders[core], 1u << current_cpu->cpu_index);
    }
    qemu_set_irq(w->line[core], level);
}

static void wakeup_wait(ARMCPU *cpu, void *opaque)
{
    SX7Wakeups *w = opaque;
    CPUState *cs = CPU(cpu);
    if (cs->exception_index != EXCP_IRQ) {
        return;
    }
    uint32_t senders = qatomic_xchg(&w->senders[cs->cpu_index], 0);
    if (!senders) {
        return;
    }
    bql_unlock();
    int64_t start = get_clock(), waited = 0;
    while (senders && waited < WAKEUP_LIMIT_NS && !qatomic_read(&cs->has_waiter)) {
        if (!wakeup_masked(qemu_get_cpu(ctz32(senders)))) {
            senders &= senders - 1;
            continue;
        }
        if (waited < WAKEUP_SPIN_NS) {
            cpu_relax();
        } else {
            g_usleep(20);
        }
        waited = get_clock() - start;
    }
    bql_lock();
}

static void wakeup_connect(SysBusDevice *cluster, unsigned cores)
{
    SX7Wakeups *w = g_new0(SX7Wakeups, 1);
    qemu_irq *lines = qemu_allocate_irqs(wakeup_line, w, cores);
    for (unsigned i = 0; i < cores; i++) {
        CPUState *cs = qemu_get_cpu(i);
        w->line[i] = qdev_get_gpio_in(DEVICE(cs), ARM_CPU_IRQ);
        sysbus_connect_irq(cluster, i, lines[i]);
        arm_register_pre_el_change_hook(ARM_CPU(cs), wakeup_wait, w);
    }
}

#endif
