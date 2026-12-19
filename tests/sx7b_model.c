/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise both processor views of the SX7B board's model word (hardware/lumo-model.h)
 * without starting a guest. */
#include <assert.h>
#include "../hardware/lumo-model.h"

static void check(uint32_t base)
{
    assert(!sx7b_model_register(base - 1));
    assert(!sx7b_model_register(base + 4));
    for (unsigned lane = 0; lane < 4; lane++) {
        assert(sx7b_model_register(base + lane));
    }
    assert(sx7b_model_read(base, 4) == 0x9710);
    assert(sx7b_model_read(base, 2) == 0x9710);
    assert(sx7b_model_read(base + 2, 2) == 0);
    assert(sx7b_model_read(base, 1) == 0x10);
    assert(sx7b_model_read(base + 1, 1) == 0x97);
    assert(sx7b_model_read(base + 2, 1) == 0);
    assert(sx7b_model_read(base + 3, 1) == 0);
}

int main(void)
{
    check(0xf500e000u);
    check(0x1500e000u);
    return 0;
}
