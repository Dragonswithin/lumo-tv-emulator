/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise both processor views of each board's model word (hardware/lumo-model.h)
 * without starting a guest. */
#include <assert.h>
#include "../hardware/lumo-model.h"

static void check(uint32_t base)
{
    assert(!sx7_model_register(base - 1));
    assert(!sx7_model_register(base + 4));
    for (unsigned lane = 0; lane < 4; lane++) {
        assert(sx7_model_register(base + lane));
    }
    assert(sx7_model_read(base, 4) == SX7_MODEL);
    assert(sx7_model_read(base, 2) == SX7_MODEL);
    assert(sx7_model_read(base + 2, 2) == 0);
    assert(sx7_model_read(base, 1) == (SX7_MODEL & 255));
    assert(sx7_model_read(base + 1, 1) == 0x97);
    assert(sx7_model_read(base + 2, 1) == 0);
    assert(sx7_model_read(base + 3, 1) == 0);
}

int main(void)
{
    check(0xf500e000u);
    check(0x1500e000u);
    return 0;
}
