/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host-only IRQ 116 accounting on the profile 488 observation page. */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>

#define qatomic_read(p) (*(p))
#define qatomic_set(p, v) (*(p) = (v))
#define le32_to_cpu(v) (v)
#define cpu_to_le32(v) (v)
enum { QEMU_CLOCK_VIRTUAL };
static uint8_t *sx7b_observation_page;
static int64_t now;
static int64_t qemu_clock_get_ns(int clock)
{
    assert(clock == QEMU_CLOCK_VIRTUAL);
    return now;
}
#include "../hardware/lumo-mixer-irq.h"

int main(void)
{
    uint32_t video[0x7000 / 4] = {0};
    sx7a_mixer_enable(116, true);
    sx7a_mixer_rise(false, false, false, 0);
    sx7a_mixer_ack(116, 0);
    sx7b_observation_page = (uint8_t *)video;
    uint32_t *p = mix_irq_words();
    uint32_t *rx = mix_irq_receivers();
    assert(rx == &video[0x6b00 / 4] && RXI_TIMERS == 12 && RXI_WORDS == 16);
    rx[-1] = rx[RXI_WORDS] = 41;
    assert(p == &video[0x6280 / 4] && MIX_WORDS == 32);
    p[-1] = p[MIX_WORDS] = 17;
    sx7a_mixer_enable(29, true);
    sx7a_mixer_ack(29, 1);
    sx7a_mixer_ack(116, -1);
    sx7a_mixer_ack(116, 4);
    for (int i = 0; i < MIX_WORDS; ++i) {
        assert(!p[i]);
    }
    /* An edge while disabled from reset has no explicit mask interval. */
    sx7a_mixer_rise(false, false, false, 0);
    sx7a_mixer_enable(116, true);
    assert(!p[MIX_WHILE_OFF] && !p[MIX_RESUME_MS]);
    now = 125000000;
    sx7a_mixer_ack(116, 0);
    assert(p[MIX_FIRST_ACK_MS] == 125 && !p[MIX_RESUME_ACK_MS]);
    video[BLEND_BOUNDARIES / 4] = UINT32_MAX - 1;
    video[PANEL_FRAMES / 4] = 49;
    video[PANEL_CLEARED / 4] = 43;
    video[SX7A_RX_CLOCK / 4] = 0x18010;
    video[SX7A_RX_READ / 4] = 0x28010;
    uint32_t *timers = video + SX7B_TIMER_BASE / 4;
    timers[0] = SX7B_TIMER_HIGH - 1; /* wrap during mask */
    sx7b_timer_line(29, 2, 1);
    sx7b_timer_ack(29, 2);
    now = 8246123456;
    sx7a_mixer_enable(116, false);
    assert(!p[MIX_INTERVAL_READY]);
    assert(rx[RXI_TIMERS] == SX7B_TIMER_HIGH - 1 && !rx[RXI_TIMERS + 1]);
    sx7b_timer_ack(29, 0);
    sx7b_timer_line(29, 2, 0);
    sx7b_timer_ack(29, 2);
    sx7b_timer_ack(29, 2);
    sx7b_timer_line(29, 8, 1);
    video[BLEND_BOUNDARIES / 4] = 1;
    video[BLEND_SKIPPED / 4] = 4;
    video[BLEND_PENDING / 4] = 1;
    video[PANEL_FRAMES / 4] = 58;
    video[PANEL_SKIPPED / 4] = 2;
    video[PANEL_LATCHED / 4] = 3;
    video[PANEL_CLEARED / 4] = 49;
    video[SX7A_RX_READ / 4] = 0x18010;
    video[SX7A_HDMI5_CLOCK / 4] = video[SX7A_HDMI5_READ / 4] = 0x8010;
    sx7a_mixer_rise(false, false, true, 1);
    /* HDMI 4 appears only on an intervening IRQ rise. Neither stale
     * timing read matches the changed signal at that instant. */
    video[SX7A_RX_CLOCK / 4] = 0x48010;
    video[SX7A_HDMI5_CLOCK / 4] = 0x8004;
    sx7a_mixer_rise(false, true, true, 1);
    assert(!rx[RXI_VERSION]);
    video[SX7A_RX_CLOCK / 4] = 0x18010;
    video[SX7A_HDMI5_CLOCK / 4] = 0x8010;
    assert(!p[MIX_ENABLED] && p[MIX_DISABLE_MS] == 8246);
    now = 19934999999;
    sx7a_mixer_enable(116, true);
    now = 19935111111;
    sx7a_mixer_ack(116, 2);
    now = 20000000000;
    sx7a_mixer_rise(true, false, true, 8);
    sx7a_mixer_ack(116, 3);
    video[BLEND_BOUNDARIES / 4] = 90;
    video[SX7A_HDMI5_CLOCK / 4] = 0;
    sx7b_timer_ack(29, 3); /* too late for the first interval */
    sx7a_mixer_enable(116, false);
    sx7a_mixer_rise(false, false, true, 2);
    sx7a_mixer_enable(116, true);
    sx7a_mixer_ack(116, 1);
    assert(p[MIX_ENABLES] == 3 && p[MIX_DISABLES] == 2 && p[MIX_ENABLED]);
    assert(p[MIX_RISES] == 5 && p[MIX_MASKED] == 4 && p[MIX_PENDING] == 1);
    assert(p[MIX_EDGE] == 4 && p[MIX_NO_TARGET] == 1);
    assert(p[MIX_DISABLE_MS] == 8246 && p[MIX_RESUME_MS] == 19934);
    assert(p[MIX_WHILE_OFF] == 2 && p[MIX_RESUME_ACK_MS] == 19935 && p[MIX_FIRST_ACK_MS] == 125);
    assert(p[MIX_RESUME_SUBMS_NS] == 999999 && p[MIX_ACK_SUBMS_NS] == 111111);
    assert(p[MIX_ACK_READY] == 1 && !p[MIX_RISES_TO_ACK]);
    assert(p[MIX_INTERVAL_READY] == SX7A_MASK_V1 && p[MIX_DISABLE_SUBMS_NS] == 123456);
    assert(p[MIX_OFF_BOUNDARIES] == 3 && p[MIX_OFF_SKIPPED] == 4 && p[MIX_OFF_PENDING] == 1);
    assert(p[MIX_OFF_PANEL] == 9 && p[MIX_OFF_PANEL_SKIPPED] == 2);
    assert(p[MIX_OFF_PANEL_LATCHED] == 3 && p[MIX_OFF_PANEL_CLEARED] == 6);
    assert(p[MIX_LOCKS_BEFORE] == 1 && p[MIX_LOCKS_AFTER] == (1 | 16 | 32 | 64));
    assert(rx[RXI_VERSION] == SX7A_RXI_V1 && rx[RXI_PULSES] == 2);
    assert(rx[RXI_TIMERS] == (SX7B_TIMER_HIGH | 1));
    assert(rx[RXI_TIMERS + 1] == SX7B_TIMER_HIGH);
    assert(rx[RXI_TIMERS + 2] == (SX7B_TIMER_HIGH | 2));
    assert(rx[RXI_TIMERS + 3] == SX7B_TIMER_HIGH);
    const uint32_t locked[] = {1, 0, 0, 1, 2}, sampled[] = {1, 0, 0, 0, 1};
    for (unsigned i = 0; i < 5; ++i) {
        assert(rx[RXI_LOCKS + i] == locked[i] && rx[RXI_READS + i] == sampled[i]);
    }
    assert(rx[-1] == 41 && rx[RXI_WORDS] == 41);
    assert(p[MIX_CPU0] == 1 && p[MIX_CPU1] == 1 && p[MIX_CPU2] == 1 && p[MIX_CPU3] == 1);
    assert(p[-1] == 17 && p[MIX_WORDS] == 17);
    /* A short interval at virtual time zero is distinct from missing data. */
    for (int i = 0; i < MIX_WORDS; ++i) {
        p[i] = 0;
    }
    for (unsigned i = 0; i < 4; ++i) {
        timers[i] = 0;
    }
    now = 0;
    sx7a_mixer_enable(116, true);
    sx7a_mixer_enable(116, false);
    for (unsigned i = 0; i < RXI_WORDS; ++i) {
        assert(!rx[i]);
    }
    now = 14000;
    sx7a_mixer_enable(116, true);
    sx7a_mixer_rise(true, false, true, 1);
    sx7a_mixer_rise(true, true, true, 1);
    assert(!p[MIX_ACK_READY]);
    now = 27800;
    sx7a_mixer_ack(116, 1);
    now = 1100000;
    sx7a_mixer_rise(true, false, true, 1);
    sx7a_mixer_ack(116, 2);
    assert(!p[MIX_RESUME_ACK_MS] && p[MIX_ACK_READY] && p[MIX_RISES_TO_ACK] == 2);
    assert(p[MIX_RESUME_SUBMS_NS] == 14000 && p[MIX_ACK_SUBMS_NS] == 27800);
    assert(p[MIX_INTERVAL_READY] == SX7A_MASK_V1 && !p[MIX_OFF_BOUNDARIES]);
    assert(rx[RXI_VERSION] == SX7A_RXI_V1 && !rx[RXI_PULSES]);
    return 0;
}
