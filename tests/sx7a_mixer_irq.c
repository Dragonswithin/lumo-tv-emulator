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
    uint32_t video[0x6300 / 4] = {0};
    sx7a_mixer_enable(116, true);
    sx7a_mixer_rise(false, false, false, 0);
    sx7a_mixer_ack(116, 0);
    sx7b_observation_page = (uint8_t *)video;
    uint32_t *p = mix_irq_words();
    assert(p == &video[0x6280 / 4] && MIX_WORDS == 16);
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
    now = 8246123456;
    sx7a_mixer_enable(116, false);
    sx7a_mixer_rise(false, false, true, 1);
    sx7a_mixer_rise(false, true, true, 1);
    assert(!p[MIX_ENABLED] && p[MIX_DISABLE_MS] == 8246);
    now = 19934999999;
    sx7a_mixer_enable(116, true);
    now = 19935111111;
    sx7a_mixer_ack(116, 2);
    now = 20000000000;
    sx7a_mixer_rise(true, false, true, 8);
    sx7a_mixer_ack(116, 3);
    sx7a_mixer_enable(116, false);
    sx7a_mixer_rise(false, false, true, 2);
    sx7a_mixer_enable(116, true);
    sx7a_mixer_ack(116, 1);
    assert(p[MIX_ENABLES] == 3 && p[MIX_DISABLES] == 2 && p[MIX_ENABLED]);
    assert(p[MIX_RISES] == 5 && p[MIX_MASKED] == 4 && p[MIX_PENDING] == 1);
    assert(p[MIX_EDGE] == 4 && p[MIX_NO_TARGET] == 1);
    assert(p[MIX_DISABLE_MS] == 8246 && p[MIX_RESUME_MS] == 19934);
    assert(p[MIX_WHILE_OFF] == 2 && p[MIX_FIRST_ACK_MS] == 19935);
    assert(!p[MIX_CPU0] && p[MIX_CPU1] == 1 && p[MIX_CPU2] == 1 && p[MIX_CPU3] == 1);
    assert(p[-1] == 17 && p[MIX_WORDS] == 17);
    return 0;
}
