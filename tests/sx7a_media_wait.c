/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A media core can stop polling only if the next iteration of the
 * interrupt-enabled scheduler is side-effect free. */
#include <assert.h>
#include "../hardware/lumo-media-wait.h"

static void valid(unsigned target, unsigned base, unsigned mask, uint32_t addr)
{
    uint32_t status = 0x10000401, regs[32] = {0};
    regs[base] = addr;
    regs[mask] = status & ~1u;
    uint32_t code[] = {
        0x3c000000u | base << 16 | ((addr + 0x8000u) >> 16),
        0x24000000u | base << 21 | base << 16 | (addr & 65535),
        0x8c000000u | base << 21 | target << 16,
        0, 0x1000fffdu | target << 21, 0,
        0x40806000u | mask << 16,
    };
    assert(sx7a_wait_word(code, regs, status) == addr);
    for (unsigned i = 0; i < 7; ++i) {
        for (unsigned bit = 0; bit < 32; bit++) {
            code[i] ^= 1u << bit;
            assert(!sx7a_wait_word(code, regs, status));
            code[i] ^= 1u << bit;
        }
    }
    assert(!sx7a_wait_word(code, regs, status & ~1u));
    assert(!sx7a_wait_word(code, regs, status ^ 0x400));
    regs[target] = 1;
    assert(!sx7a_wait_word(code, regs, status));
    regs[target] = 0;
    regs[base] += 4;
    assert(!sx7a_wait_word(code, regs, status));
    /* Change both the constant and the register. Reject disallowed segments
     * (including the read-to-claim semaphore page) and unaligned words. */
    uint32_t bad[] = {0, 0x7ffffffc, 0x80000002, 0x90000000, 0x95024070, 0xa0010000, 0xfffffffc};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        regs[base] = bad[i];
        code[0] = (code[0] & 0xffff0000u) | ((bad[i] + 0x8000u) >> 16);
        code[1] = (code[1] & 0xffff0000u) | (bad[i] & 65535);
        assert(!sx7a_wait_word(code, regs, status));
    }
}

int main(void)
{
    assert(!sx7a_wait_pc(0x80000004));
    assert(sx7a_wait_pc(0x80000008));
    assert(!sx7a_wait_pc(0x80000009));
    assert(sx7a_wait_pc(0x8fffffec));
    assert(!sx7a_wait_pc(0x8ffffff0));
    assert(!sx7a_wait_pc(0xffffffff));
    valid(8, 9, 10, 0x8bfa64c8);
    valid(8, 9, 10, 0x8d1464dc);
    valid(7, 15, 31, 0x80000000);
    valid(31, 1, 18, 0x8ffffffc);
    valid(3, 28, 6, 0x80608000);
}
