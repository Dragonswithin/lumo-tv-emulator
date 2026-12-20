/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7A profile 488, host-only VBlender observations. The ARM GIC
 * serializes its own state changes. No guest registers, callbacks or
 * IRQ decisions depend on these counters. */
#ifndef LUMO_MIXER_IRQ_H
#define LUMO_MIXER_IRQ_H

#include "lumo-connectors.h"
#include "lumo-frame-stats.h"

#define SX7A_MIXER_IRQ 116
#define SX7A_GIC_MIXER 0x6280u
#define SX7A_MASK_V1   0x314b534du
#define SX7A_MASK_RX   0x6b00u
#define SX7A_RXI_V1    0x31495852u

/* Per-port observations on IRQ rises during the first explicit mask.
 * Keep the original endpoint and GPU pages at their existing offsets. */
enum { RXI_VERSION, RXI_PULSES, RXI_LOCKS, RXI_READS = RXI_LOCKS + 5, RXI_WORDS = RXI_READS + 5 };
_Static_assert(SX7A_MASK_RX + 4u * RXI_WORDS <= 0x7000u, "IRQ report overlaps I2C counters");

/* Low nibble is the currently locked main port (1–4) or zero. */
enum { MIX_MAIN_READ = 16, MIX_HDMI5_LOCK = 32, MIX_HDMI5_READ = 64 };

enum {
    MIX_ENABLES, MIX_DISABLES, MIX_ENABLED, MIX_RISES,
    MIX_MASKED, MIX_PENDING, MIX_EDGE, MIX_NO_TARGET,
    MIX_CPU0, MIX_CPU1, MIX_CPU2, MIX_CPU3,
    MIX_DISABLE_MS, MIX_RESUME_MS, MIX_WHILE_OFF, MIX_FIRST_ACK_MS,
    MIX_RESUME_ACK_MS, MIX_RESUME_SUBMS_NS, MIX_ACK_SUBMS_NS,
    MIX_RISES_TO_ACK, MIX_ACK_READY,
    MIX_OFF_BOUNDARIES, MIX_OFF_SKIPPED, MIX_OFF_PENDING,
    MIX_OFF_PANEL, MIX_OFF_PANEL_SKIPPED, MIX_OFF_PANEL_LATCHED,
    MIX_OFF_PANEL_CLEARED, MIX_LOCKS_BEFORE, MIX_LOCKS_AFTER,
    MIX_DISABLE_SUBMS_NS, MIX_INTERVAL_READY, MIX_WORDS
};
_Static_assert(SX7A_GIC_MIXER + 4u * MIX_WORDS <= 0x6300u,
               "IRQ report overlaps the Utgard counters");

static uint32_t *mix_irq_words(void)
{
    return (uint32_t *)(sx7b_observation_page + SX7A_GIC_MIXER);
}

static uint32_t mix_irq_count(uint32_t *p)
{
    uint32_t n = le32_to_cpu(qatomic_read(p)) + 1u;
    qatomic_set(p, cpu_to_le32(n));
    return n;
}

/* Return the nanoseconds within the stamped millisecond. One virtual
 * clock sample must supply both parts even at the millisecond boundary. */
static uint32_t mix_irq_stamp(uint32_t *p)
{
    uint64_t ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t ms = ns / 1000000;
    qatomic_set(p, cpu_to_le32(ms));
    return ns % 1000000;
}

static uint32_t mix_irq_sample(unsigned offset)
{
    uint32_t *word = (uint32_t *)(sx7b_observation_page + offset);
    return le32_to_cpu(qatomic_read(word));
}

static unsigned mix_irq_locks(void)
{
    uint32_t main = mix_irq_sample(SX7A_RX_CLOCK);
    uint32_t aux = mix_irq_sample(SX7A_HDMI5_CLOCK);
    unsigned locks = (main >> 16) & 15u;
    if (main && main == mix_irq_sample(SX7A_RX_READ)) {
        locks |= MIX_MAIN_READ;
    }
    if (aux) {
        locks |= MIX_HDMI5_LOCK;
        if (aux == mix_irq_sample(SX7A_HDMI5_READ)) {
            locks |= MIX_HDMI5_READ;
        }
    }
    return locks;
}

static uint32_t *mix_irq_receivers(void)
{
    return (uint32_t *)(sx7b_observation_page + SX7A_MASK_RX);
}

/* A matching read can persist across many pulses. This counts observations
 * of that state, not guest I/O operations or distinct frames. */
static void mix_irq_pulse_sample(void)
{
    uint32_t *rx = mix_irq_receivers();
    unsigned bits = mix_irq_locks(), main = bits & 15u;
    mix_irq_count(&rx[RXI_PULSES]);
    if (main >= 1 && main <= 4) {
        mix_irq_count(&rx[RXI_LOCKS + main - 1]);
        if (bits & MIX_MAIN_READ) {
            mix_irq_count(&rx[RXI_READS + main - 1]);
        }
    }
    if (bits & MIX_HDMI5_LOCK) {
        mix_irq_count(&rx[RXI_LOCKS + 4]);
        if (bits & MIX_HDMI5_READ) {
            mix_irq_count(&rx[RXI_READS + 4]);
        }
    }
}

/* Save one baseline, then replace it with deltas at the first unmask.
 * The display processor has its own clock. Sample its published counters
 * individually, never subtract its timestamps from the ARM's. Receiver
 * locks at the two endpoints say nothing about the intervening cable state. */
static void mix_irq_interval(uint32_t *p, bool end)
{
    static const unsigned fields[] = {
        BLEND_BOUNDARIES, BLEND_SKIPPED, BLEND_PENDING, PANEL_FRAMES,
        PANEL_SKIPPED, PANEL_LATCHED, PANEL_CLEARED,
    };
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        uint32_t *dst = p + MIX_OFF_BOUNDARIES + i;
        uint32_t n = mix_irq_sample(fields[i]);
        if (end) {
            n -= le32_to_cpu(qatomic_read(dst));
        }
        qatomic_set(dst, cpu_to_le32(n));
    }
    uint32_t *rx = mix_irq_receivers();
    unsigned locks = mix_irq_locks();
    qatomic_set(&p[end ? MIX_LOCKS_AFTER : MIX_LOCKS_BEFORE], cpu_to_le32(locks));
    if (end) {
        qatomic_set(&rx[RXI_VERSION], cpu_to_le32(SX7A_RXI_V1));
        __atomic_thread_fence(__ATOMIC_RELEASE);
        qatomic_set(&p[MIX_INTERVAL_READY], cpu_to_le32(SX7A_MASK_V1));
    } else {
        for (unsigned i = 0; i < RXI_WORDS; ++i) {
            qatomic_set(&rx[i], 0);
        }
    }
}

/* Only actual changes of the interrupt's distributor enable bit.
 * Preserve the first disable interval even if Linux later masks it
 * repeatedly. Time is in the ARM virtual clock domain. */
static void sx7a_mixer_enable(int irq, bool enable)
{
    if (irq != SX7A_MIXER_IRQ || !sx7b_observation_page) {
        return;
    }
    uint32_t *p = mix_irq_words();
    if (enable) {
        if (le32_to_cpu(qatomic_read(&p[MIX_DISABLES])) == 1) {
            uint32_t fraction = mix_irq_stamp(&p[MIX_RESUME_MS]);
            qatomic_set(&p[MIX_RESUME_SUBMS_NS], cpu_to_le32(fraction));
            mix_irq_interval(p, true);
        }
        mix_irq_count(&p[MIX_ENABLES]);
    } else if (mix_irq_count(&p[MIX_DISABLES]) == 1) {
        uint32_t fraction = mix_irq_stamp(&p[MIX_DISABLE_MS]);
        qatomic_set(&p[MIX_DISABLE_SUBMS_NS], cpu_to_le32(fraction));
        mix_irq_interval(p, false);
    }
    qatomic_set(&p[MIX_ENABLED], cpu_to_le32(enable));
}

/* Sample pending before QEMU latches this rising edge. A pending bit
 * can already be set while the distributor has this line disabled. */
static void sx7a_mixer_rise(bool enabled, bool pending, bool edge, int target)
{
    if (!sx7b_observation_page) {
        return;
    }
    uint32_t *p = mix_irq_words();
    if (!enabled) {
        mix_irq_count(&p[MIX_MASKED]);
        if (le32_to_cpu(qatomic_read(&p[MIX_DISABLES])) == 1) {
            mix_irq_count(&p[MIX_WHILE_OFF]);
            mix_irq_pulse_sample();
        }
    } else if (le32_to_cpu(qatomic_read(&p[MIX_DISABLES])) == 1 &&
               !qatomic_read(&p[MIX_ACK_READY])) {
        mix_irq_count(&p[MIX_RISES_TO_ACK]);
    }
    if (pending) {
        mix_irq_count(&p[MIX_PENDING]);
    }
    if (edge) {
        mix_irq_count(&p[MIX_EDGE]);
    }
    if (!target) {
        mix_irq_count(&p[MIX_NO_TARGET]);
    }
    mix_irq_count(&p[MIX_RISES]);
}

static void sx7a_mixer_ack(int irq, int cpu)
{
    if (irq != SX7A_MIXER_IRQ || cpu < 0 || cpu >= 4 || !sx7b_observation_page) {
        return;
    }
    uint32_t *p = mix_irq_words();
    if (!qatomic_read(&p[MIX_CPU0]) && !qatomic_read(&p[MIX_CPU1]) &&
        !qatomic_read(&p[MIX_CPU2]) && !qatomic_read(&p[MIX_CPU3])) {
        mix_irq_stamp(&p[MIX_FIRST_ACK_MS]);
    }
    /* A pre-mask acknowledgement says nothing about CPU service after
     * the first unmask. Do not borrow one from a later enable interval. */
    if (le32_to_cpu(qatomic_read(&p[MIX_DISABLES])) == 1 &&
        qatomic_read(&p[MIX_ENABLED]) && !qatomic_read(&p[MIX_ACK_READY])) {
        uint32_t fraction = mix_irq_stamp(&p[MIX_RESUME_ACK_MS]);
        qatomic_set(&p[MIX_ACK_SUBMS_NS], cpu_to_le32(fraction));
        qatomic_set(&p[MIX_ACK_READY], cpu_to_le32(1));
    }
    mix_irq_count(&p[MIX_CPU0 + cpu]);
}

#endif
