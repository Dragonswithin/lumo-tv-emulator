/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Only the private counters are available to this observer. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

static uint8_t page[4200];

static uint32_t sx7_get(uint8_t *buffer, uint32_t offset, unsigned size)
{
    uint32_t value;
    assert(buffer == page && size == 4 && offset >= 4160 && offset < 4192 && !(offset & 3));
    memcpy(&value, buffer + offset, size);
    return value;
}

static void sx7_put(uint8_t *buffer, uint32_t offset, unsigned size, uint32_t value)
{
    assert(buffer == page && size == 4 && offset >= 4160 && offset < 4192 && !(offset & 3));
    memcpy(buffer + offset, &value, size);
}

#include "../hardware/lumo-polls.h"

int main(void)
{
    sx7a_count_poll(NULL, SX7A_POLL_A, 0);
    sx7a_count_poll(page, SX7A_POLL_B, 4);
    sx7a_count_poll(page, SX7A_POLL_B + 1, 2);
    sx7a_count_poll(page, SX7A_POLL_A - 4, 1);
    assert(memcmp(page, (uint8_t[sizeof(page)]){0}, sizeof(page)) == 0);
    for (unsigned i = 0; i < 4; i++) {
        for (unsigned n = 0; n <= i; n++) {
            sx7a_count_poll(page, 0xf104425cu, i);
            sx7a_count_poll(page, 0xf10443e0u, 3 - i);
        }
    }
    for (unsigned i = 0; i < 4; i++) {
        assert(sx7_get(page, 4160 + 8 * i, 4) == i + 1);
        assert(sx7_get(page, 4164 + 8 * i, 4) == 4 - i);
    }
    sx7_put(page, 4188, 4, UINT32_MAX);
    sx7a_count_poll(page, SX7A_POLL_B, 3);
    assert(sx7_get(page, 4188, 4) == 0);
    return 0;
}
