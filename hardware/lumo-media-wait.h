/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Recognize an interrupt-enabled scheduler waiting for a ready pointer in
 * ordinary RAM. No guest addresses or instruction substitutions. */
#ifndef LUMO_MEDIA_WAIT_H
#define LUMO_MEDIA_WAIT_H

#include <stdbool.h>
#include <stdint.h>

/* The media machines map just the first 256 MiB as low DRAM. The upper
 * half of KSEG0 would access peripherals, including read-to-claim cells. */
static inline bool sx7a_wait_pc(uint32_t pc)
{
    return !(pc & 3) && pc >= 0x80000008u && pc <= 0x8fffffecu;
}

/* code[2] is the next instruction, not a PC sampled while TCG runs.
 * LUI + ADDIU; loop: LW, NOP, BEQZ loop, NOP; MTC0 Status (mask IE).
 * Require a zero result from the last load and an unchanged base register.
 * A productive delay slot, a self-updating address, a different interrupt
 * mask or any other polling idiom requires normal CPU execution. */
static inline uint32_t sx7a_wait_word(const uint32_t code[7],
                                      const uint32_t regs[32], uint32_t status)
{
    unsigned base = (code[2] >> 21) & 31;
    unsigned val = (code[2] >> 16) & 31;
    unsigned mask = (code[6] >> 16) & 31;
    if (!base || !val || base == val || !mask || mask == val || mask == base ||
        !(status & 1) || regs[mask] != (status & ~1u) || regs[val] ||
        (code[2] & 0xfc00ffffu) != 0x8c000000u || code[3] ||
        code[4] != (0x1000fffdu | (val << 21)) || code[5] ||
        (code[6] & 0xffe0ffffu) != 0x40806000u ||
        (code[0] >> 16) != (0x3c00u | base) ||
        (code[1] >> 16) != (0x2400u | (base << 5) | base)) {
        return 0;
    }
    uint32_t address = (code[0] << 16) + (uint32_t)(int16_t)code[1];
    return address == regs[base] && (address & 0xf0000003u) == 0x80000000u
         ? address : 0;
}

#endif
