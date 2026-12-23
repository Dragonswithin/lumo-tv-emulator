/* SPDX-License-Identifier: GPL-2.0-or-later */
/* AV-core side of the SX7A's HEVC decoder, a signal processor with its own
 * microcode that the stock firmware calls VDsp. This header owns its run
 * control and its interrupt as the AV firmware sees them, and two host-only
 * words shared with the decoder process. That process does all the work
 * (hardware/avd-vdsp.h). Pointers in the processor's memory at 0x11034000
 * are plain register-file words and need no code here.
 *
 * Boot: firmware holds the processor in reset with CONTROL.RUN clear while
 * it loads the microcode and sets up shared memory, then sets RUN. RUNS
 * counts both edges, so it is odd while the processor runs, and a stop and
 * start between two looks at it still shows. There is no doorbell. The
 * firmware leaves commands in shared memory, and the decoder process polls
 * for them.
 *
 * An interrupt is pending while EVENTS differs from the value sampled at
 * the last acknowledge, as in hardware/lumo-avd.h. The CPU thread holds the
 * device lock for every call. Without a decoder process nothing answers,
 * and the firmware waits for its first message without a time limit.
 * Register meanings come from the stock firmware's use only. */
#ifndef LUMO_VDSP_H
#define LUMO_VDSP_H

#include "lumo-avd.h"

#define VDSP_CONTROL 0x11008018u
#define VDSP_RUN     0x00000001u
#define VDSP_ACK     0x1001403cu
#define VDSP_IRQ     33u

/* Word indexes at AVD_PAGE, behind those of the stream decoder. The core
 * writes RUNS and the decoder process writes EVENTS. */
enum { VDSP_RUNS = 12, VDSP_EVENTS };

typedef struct {
    uint32_t *words;
    uint32_t seen;
} SX7Vdsp;

static inline bool vdsp_pending(const SX7Vdsp *d)
{
    return d->words && __atomic_load_n(d->words + VDSP_EVENTS, __ATOMIC_ACQUIRE) != d->seen;
}

static inline void vdsp_run(SX7Vdsp *d, bool run)
{
    if (d->words && (__atomic_load_n(d->words + VDSP_RUNS, __ATOMIC_RELAXED) & 1) != run) {
        d->seen = __atomic_load_n(d->words + VDSP_EVENTS, __ATOMIC_ACQUIRE);
        __atomic_add_fetch(d->words + VDSP_RUNS, 1, __ATOMIC_SEQ_CST);
        avd_wake(d->words);
    }
}

/* Handle one complete 32-bit AV CPU store. Returns true when the interrupt
 * input may have fallen. */
static inline bool vdsp_write(SX7Vdsp *d, uint32_t reg, uint32_t value)
{
    if (reg == VDSP_CONTROL) {
        vdsp_run(d, value & VDSP_RUN);
        return true;
    }
    if (reg == VDSP_ACK && !value && d->words) {
        d->seen = __atomic_load_n(d->words + VDSP_EVENTS, __ATOMIC_ACQUIRE);
        return true;
    }
    return false;
}

#endif
