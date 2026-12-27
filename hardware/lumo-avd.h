/* SPDX-License-Identifier: GPL-2.0-or-later */
/* AV-core side of the SX7A stream decoder (AVD), an Amphion Malone VPU
 * with its own processor. This header owns the decoder's control,
 * doorbell and interrupt registers as the AV firmware sees them, and the
 * host-only words shared with the separate decoder process
 * (hardware/avd-engine.c). It never touches rings, streams or pictures.
 *
 * Boot: firmware sets CONTROL.RUN, then writes the physical address of
 * its shared interface block to MAILBOX. The first such write after RUN
 * starts the engine. Later MAILBOX writes only carry per-stream stop
 * bits. Clearing RUN stops the engine until the next boot.
 *
 * Both event words are free-running counters with one writer each. The
 * CPU thread holds the device lock for every call here. An interrupt is
 * pending while EVENTS differs from the value sampled at the last
 * acknowledge, so an event posted during the acknowledge raises again.
 *
 * Without a decoder process nothing answers and the firmware's own boot
 * timeout applies. Register meanings come from the stock firmware's use
 * and the mainline Linux Amphion driver, not from a measured part. */
#ifndef LUMO_AVD_H
#define LUMO_AVD_H

#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

#define AVD_CONTROL  0x110ff000u
#define AVD_RUN      0x00000002u
#define AVD_MAILBOX  0x112dc050u
#define AVD_DOORBELL 0x112fd414u
#define AVD_RING     0x5e000000u
#define AVD_ACK      0x112fd418u
#define AVD_ACK_BITS 0x3e000000u
#define AVD_IRQ      19u

/* Word indexes at AVD_PAGE in the 1 MiB sx7video file. The core writes
 * EPOCH, BASE, COMMANDS and the SCAN words: the frame that the scan-out
 * engine (hardware/lumo-mpegdisp.h) reads for the main picture, the field of
 * it, the three fields shown before and the period of one scan. SCAN is
 * odd during an update. The engine writes READY and EVENTS. The HEVC and
 * VP9 decoders have words 12 to 16 (hardware/lumo-vdsp.h, hardware/lumo-g2.h).
 * CLOCK and DEADLINE are aligned pairs of words in AV virtual ns. */
#define AVD_PAGE 0x8000u
#define AVD_V1   0x31445641u
enum {
    AVD_READY, AVD_EPOCH, AVD_BASE, AVD_COMMANDS, AVD_EVENTS,
    AVD_SCAN = 8, AVD_SCAN_LUMA, AVD_SCAN_CHROMA, AVD_SCAN_BLANK,
    AVD_SCAN_FIELD = 17, AVD_SCAN_PAST, AVD_SCAN_PERIOD = 21,
    AVD_CLOCK = 22, AVD_DEADLINE = 24, AVD_WORDS = 26,
};
enum { AVD_FRAME, AVD_FIELD_TOP, AVD_FIELD_BOTTOM }; /* AVD_SCAN_FIELD */

struct avd_scan {
    uint32_t luma, chroma;
    bool blank;
    uint32_t field;   /* AVD_FRAME for a progressive scan */
    uint32_t past[3]; /* luma of the fields shown one, two and three fields ago */
    uint32_t period;  /* ns per frame or field */
};

typedef struct {
    uint32_t *words;
    uint32_t seen;
} SX7Avd;

/* COMMANDS is also the futex word. The engine samples it before looking
 * for work, so a doorbell between that look and its wait returns at once. */
static inline void avd_wake(uint32_t *words)
{
    __atomic_add_fetch(words + AVD_COMMANDS, 1, __ATOMIC_SEQ_CST);
    syscall(SYS_futex, words + AVD_COMMANDS, FUTEX_WAKE, INT_MAX, NULL, NULL, 0);
}

/* The AV core supplies time even while idle. Virtual zero is represented
 * by one so a paused core differs from a standalone decoder with no core.
 * Only the worker posts deadlines. Claim a due deadline once, leaving
 * any newer one alone. The normal media poll covers a newly posted one. */
static inline void avd_tick(SX7Avd *d, int64_t now)
{
    if (!d->words) {
        return;
    }
    __atomic_store_n((uint64_t *)(d->words + AVD_CLOCK), (uint64_t)now + 1, __ATOMIC_RELEASE);
    uint64_t *alarm = (uint64_t *)(d->words + AVD_DEADLINE);
    uint64_t due = __atomic_load_n(alarm, __ATOMIC_ACQUIRE);
    if (due && due <= (uint64_t)now &&
        __atomic_compare_exchange_n(alarm, &due, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        avd_wake(d->words);
    }
}

static inline int64_t avd_deadline(const SX7Avd *d, int64_t now, int64_t wake)
{
    if (d->words) {
        uint64_t due = __atomic_load_n((uint64_t *)(d->words + AVD_DEADLINE), __ATOMIC_ACQUIRE);
        if (due > (uint64_t)now && due < (uint64_t)wake) {
            return due;
        }
    }
    return wake;
}

static inline bool avd_pending(const SX7Avd *d)
{
    return d->words && __atomic_load_n(d->words + AVD_EVENTS, __ATOMIC_ACQUIRE) != d->seen;
}

/* Tell the decoder process which frame is on screen, and which field of an
 * interlaced one, only when that changes. */
static inline void avd_scan(SX7Avd *d, struct avd_scan s)
{
    uint32_t *w = d->words;
    if (!w || (w[AVD_SCAN_LUMA] == s.luma && w[AVD_SCAN_CHROMA] == s.chroma && w[AVD_SCAN_BLANK] == s.blank &&
               w[AVD_SCAN_FIELD] == s.field && w[AVD_SCAN_PERIOD] == s.period)) {
        return;
    }
    __atomic_add_fetch(w + AVD_SCAN, 1, __ATOMIC_SEQ_CST);
    w[AVD_SCAN_LUMA] = s.luma;
    w[AVD_SCAN_CHROMA] = s.chroma;
    w[AVD_SCAN_BLANK] = s.blank;
    w[AVD_SCAN_FIELD] = s.field;
    w[AVD_SCAN_PERIOD] = s.period;
    for (unsigned i = 0; i < 3; i++) {
        w[AVD_SCAN_PAST + i] = s.past[i];
    }
    __atomic_add_fetch(w + AVD_SCAN, 1, __ATOMIC_SEQ_CST);
    avd_wake(d->words);
}

static inline void avd_stop(SX7Avd *d)
{
    if (!d->words) {
        return;
    }
    d->seen = __atomic_load_n(d->words + AVD_EVENTS, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(d->words + AVD_BASE, __ATOMIC_RELAXED)) {
        __atomic_store_n(d->words + AVD_BASE, 0, __ATOMIC_RELEASE);
        __atomic_add_fetch(d->words + AVD_EPOCH, 1, __ATOMIC_SEQ_CST);
        avd_wake(d->words);
    }
}

/* Handle one complete 32-bit AV CPU store. control is the current value
 * of AVD_CONTROL. Returns true when the interrupt input may have fallen. */
static inline bool avd_write(SX7Avd *d, uint32_t control, uint32_t reg, uint32_t value)
{
    if (!d->words) {
        return false;
    }
    switch (reg) {
    case AVD_CONTROL:
        if (!(value & AVD_RUN)) {
            avd_stop(d);
            return true;
        }
        return false;
    case AVD_MAILBOX:
        if ((control & AVD_RUN) && value && !(value & 0xfff) &&
            !__atomic_load_n(d->words + AVD_BASE, __ATOMIC_RELAXED)) {
            __atomic_store_n(d->words + AVD_BASE, value, __ATOMIC_RELEASE);
            __atomic_add_fetch(d->words + AVD_EPOCH, 1, __ATOMIC_SEQ_CST);
            avd_wake(d->words);
        }
        return false;
    case AVD_DOORBELL:
        if ((value & AVD_RING) == AVD_RING) {
            avd_wake(d->words);
        }
        return false;
    case AVD_ACK:
        if ((value & AVD_ACK_BITS) == AVD_ACK_BITS) {
            d->seen = __atomic_load_n(d->words + AVD_EVENTS, __ATOMIC_ACQUIRE);
            return true;
        }
        return false;
    default:
        return false;
    }
}

#endif
