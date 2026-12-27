/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Plane 1 visibility requests. Each processor owns a separate host report.
 * ARM and MIPS see the same two bytes under different bus addresses. */
#ifndef LUMO_GATES_H
#define LUMO_GATES_H

#define GATES_ARM     0x6a00u
#define GATES_DISPLAY 0x6a40u
#define GATES_AV      0x6a80u
#define GATES_V1      0x31544147u

static inline void sx7a_gate_count(uint8_t *video, unsigned at)
{
    sx7_put(video, at, 4, sx7_get(video, at, 4) + 1u);
}

/* Inspect the register immediately before the store. A write of the
 * existing bit still counts as an access but cannot complete a transition
 * on behalf of another CPU. A store touching a different byte is ignored.
 * No guest state, pending IRQ or scanout decisions depend on these counts. */
static inline void sx7a_overlay_write(uint8_t *video, uint8_t *regs, unsigned base,
                                      uint32_t reg, unsigned size, uint32_t value)
{
    uint32_t offset = reg & 0x0fffffffu;
    unsigned g = 0x09541803u - offset, l = 0x09540840u - offset;
    bool global = g < size;
    if ((!global && l >= size) || !video) {
        return;
    }
    /* Full overlay coverage includes both source sizes. Off and
     * the small startup layer do not cover the active picture. */
    unsigned slot = sx7_get(video, 4, 4) & 3;
    bool full = slot == 1 || slot == 2;
    sx7a_gate_count(video, base + (global ? 8 : 12));
    if (full) {
        sx7a_gate_count(video, base + (global ? 32 : 36));
    }
    unsigned pair = (sx7_get(regs, 0xf9541803u, 1) & 2) |
                    ((sx7_get(regs, 0xf9540840u, 1) >> 2) & 1);
    unsigned mask = global ? 2 : 1;
    unsigned bit = global ? (value >> (8 * g)) & 2 : (value >> (8 * l + 2)) & 1;
    unsigned next = (pair & ~mask) | bit;
    sx7_put(video, base + 4, 4, next);
    if (next != pair && (next == 0 || next == 3)) {
        unsigned at = base + (next ? 16 : 20);
        sx7a_gate_count(video, at);
        if (full) {
            sx7a_gate_count(video, at + 8);
        }
    }
}

#endif
