/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise both empty, read-only ports with independent counters. No real fuse data. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static uint8_t regs[128], page[8280];

static uint8_t *cell(uint8_t *area, uint32_t offset, unsigned size)
{
    assert(size == 4 && !(offset & 3));
    if (area == page) {
        assert(offset >= 8192 && offset <= sizeof(page) - 4);
        return page + offset;
    }
    assert(area == regs);
    if (offset >= 0xf1041000u) {
        assert(offset <= 0xf104103cu);
        return regs + (offset & 63);
    }
    assert(offset >= 0x11051000 && offset <= 0x1105103c);
    return regs + 64 + (offset & 63);
}

static void sx7_put(uint8_t *area, uint32_t offset, unsigned size, uint32_t word)
{
    memcpy(cell(area, offset, size), &word, size);
}

static uint32_t sx7_get(uint8_t *area, uint32_t offset, unsigned size)
{
    uint32_t word;
    memcpy(&word, cell(area, offset, size), size);
    return word;
}

#include "../hardware/lumo-otp.h"

int main(void)
{
    for (unsigned n = 0; n < 5; ++n) {
        const uint32_t base = n < 4 ? 0xf1041000u : 0x11051000u;
        const uint32_t cmd = base + 0x20;
        const uint32_t sample = 8192 + 16 * n;
        memset(regs, 0x55, sizeof(regs));
        sx7_put(page, SX7_OTP_DETACH, 4, n < 4 ? 1 : 2);
        assert(!sx7_otp_write(regs, page, cmd, base, n, 4, 0xc2000010));
        assert(sx7_get(regs, base + 0x24, 4) == 0x55555555);
        sx7_put(page, SX7_OTP_DETACH, 4, n < 4 ? 2 : 1);
        assert(sx7_otp_write(regs, page, cmd, base, n, 4, 0xc2000010));
        assert(sx7_get(regs, cmd, 4) == 0x10);
        assert(sx7_get(regs, base + 0x24, 4) == 0x10);
        assert(sx7_get(regs, (n < 4 ? SX7_OTP_DISPLAY : SX7_OTP_ARM) + 0x24, 4) == 0x55555555);
        for (unsigned i = 0x28; i <= 0x38; i += 4) {
            assert(sx7_otp_write(regs, page, base + i, base, n, 4, 0xfeed));
            assert(sx7_get(regs, base + i, 4) == 0);
        }
        assert(sx7_otp_write(regs, page, cmd, base, n, 4, 0xab000030));
        assert(sx7_get(regs, base + 0x24, 4) == SX7_OTP_ERROR);
        assert(sx7_otp_write(regs, page, cmd, base, n, 2, 0xc2000010));
        assert(sx7_otp_write(regs, page, base + 0x24, base, n, 4, SX7_OTP_DONE));
        assert(sx7_get(regs, base + 0x24, 4) == SX7_OTP_ERROR);
        assert(!sx7_otp_write(regs, page, base + 0x3c, base, n, 4, 1));
        assert(!sx7_otp_write(regs, page, cmd, base + 4, n, 4, 1));
        assert(!sx7_otp_write(regs, NULL, cmd, base, n, 4, 1));
        sx7_otp_read(page, 0x20, n, 4);
        sx7_otp_read(page, 0x24, n, 4);
        sx7_otp_read(page, 0x24, n, 2);
        sx7_otp_read(page, 0x28, n, 4);
        assert(sx7_get(page, sample, 4) == 1 && sx7_get(page, sample + 4, 4) == 1);
        assert(sx7_get(page, sample + 8, 4) == 2 && sx7_get(page, sample + 12, 4) == 1);
    }
    sx7_otp_read(page, 0x20, 5, 4);
    assert(sx7_get(page, SX7_OTP_DETACH, 4) == 1);
    return 0;
}
