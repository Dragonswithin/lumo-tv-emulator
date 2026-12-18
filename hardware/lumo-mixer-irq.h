/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7A profile 488, host-only VBlender observations. The ARM GIC
 * serializes its own state changes. No guest registers, callbacks or
 * IRQ decisions depend on these counters. */
#ifndef LUMO_MIXER_IRQ_H
#define LUMO_MIXER_IRQ_H

#define SX7A_MIXER_IRQ 116
#define SX7A_GIC_MIXER 0x6280u

enum {
    MIX_ENABLES, MIX_DISABLES, MIX_ENABLED, MIX_RISES,
    MIX_MASKED, MIX_PENDING, MIX_EDGE, MIX_NO_TARGET,
    MIX_CPU0, MIX_CPU1, MIX_CPU2, MIX_CPU3,
    MIX_DISABLE_MS, MIX_RESUME_MS, MIX_WHILE_OFF, MIX_FIRST_ACK_MS,
    MIX_WORDS
};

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

static void mix_irq_stamp(uint32_t *p)
{
    uint32_t ms = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1000000;
    qatomic_set(p, cpu_to_le32(ms));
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
            mix_irq_stamp(&p[MIX_RESUME_MS]);
        }
        mix_irq_count(&p[MIX_ENABLES]);
    } else if (mix_irq_count(&p[MIX_DISABLES]) == 1) {
        mix_irq_stamp(&p[MIX_DISABLE_MS]);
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
        }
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
    mix_irq_count(&p[MIX_CPU0 + cpu]);
}

#endif
