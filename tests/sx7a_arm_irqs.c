/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the host's count of accepted ARM interrupts in
 * hardware/lumo-arm-irqs.h: one word per line, nothing outside the table and
 * no access without the host page. That the interrupt controller calls it
 * once per acknowledgment is part of the generated boot check. */
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

#define qatomic_read(p) (*(p))
#define qatomic_set(p, v) (*(p) = (v))
#define le32_to_cpu(v) (v)
#define cpu_to_le32(v) (v)
static uint8_t *sx7b_observation_page;
#include "../hardware/lumo-arm-irqs.h"

int main(void)
{
    static uint32_t page[(ARM_IRQS + 0x1000u) / 4], expected[sizeof(page) / 4];
    uint32_t *lines = expected + ARM_IRQS / 4;
    arm_irq_count(116);
    sx7b_observation_page = (uint8_t *)page;
    const int outside[] = {-1, INT_MIN, ARM_IRQ_LINES, 1022, 1023, INT_MAX};
    for (unsigned i = 0; i < sizeof(outside) / sizeof(*outside); ++i) {
        arm_irq_count(outside[i]);
    }
    assert(!memcmp(page, expected, sizeof(page)));
    for (unsigned line = 0; line < ARM_IRQ_LINES; ++line) {
        for (unsigned n = 0; n <= line % 5; ++n) {
            arm_irq_count(line);
        }
        lines[line] = line % 5 + 1;
    }
    assert(!memcmp(page, expected, sizeof(page)));
    page[ARM_IRQS / 4 + 29] = UINT32_MAX;
    arm_irq_count(29);
    lines[29] = 0;
    assert(!memcmp(page, expected, sizeof(page)));
    return 0;
}
