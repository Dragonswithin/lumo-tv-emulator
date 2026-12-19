/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7A group 215. Only the timing and access sequence are modeled.
 * The normal board is passive. The optional public certificate experiment
 * sends one event, never reads a command value and produces no payload.
 * SX7 serializes the MMIO callbacks under the QEMU big lock. */
#ifndef LUMO_SX7A_TURING_H
#define LUMO_SX7A_TURING_H

#define SX7A_TURING_BASE 0xf1044000u
#define SX7A_TURING_TABLE 4192u
#define SX7A_TURING_LIMIT 256u
#define SX7A_TURING_OTP (SX7A_TURING_TABLE + 8 + 12 * SX7A_TURING_LIMIT)
#define SX7A_TURING_ORIGINS (SX7A_TURING_OTP + 5 * 4)
#define SX7A_TURING_ROUNDS 32u
#define SX7A_TURING_EVENT 2u

/* Between the poll counters and the port observations at 8192. The host
 * sets the first word before boot. The second counts submissions. Each
 * record has four tag bytes, followed by A and B reads before the sweep. */
typedef struct {
    unsigned prefix, owner, slot, submitted, next;
    uint32_t a, b, otp_counts[4];
    unsigned otp_origin;
    bool armed, signalled;
    enum { TURING_IDLE, TURING_POLL, TURING_SCAN, TURING_ACK } phase;
} SX7ATuring;

enum { TURING_PENDING, TURING_SCANNED, TURING_ACKED, TURING_INTERRUPTED };

static inline unsigned sx7a_turing_hits(uint8_t *page, unsigned index)
{
    unsigned hits = 0;
    for (unsigned i = 0; i < 4; i++) {
        hits += sx7_get(page, index + i, 1);
    }
    return hits;
}

/* Require exactly one open processing call and one submission per attempt.
 * The counter offsets come from the runtime marker table (lumo-markers.h).
 * A missing table, call, restart or overlap disables the test response. */
static inline bool sx7a_turing_processing(uint8_t *page, unsigned count)
{
    return SX7A_TURING_PREPARE && SX7A_TURING_LOAD && SX7A_TURING_INPUT && SX7A_TURING_RETURN &&
           count && count <= SX7A_TURING_LIMIT &&
           sx7a_turing_hits(page, SX7A_TURING_PREPARE) == count &&
           sx7a_turing_hits(page, SX7A_TURING_LOAD) == count &&
           sx7a_turing_hits(page, SX7A_TURING_INPUT) == count &&
           sx7a_turing_hits(page, SX7A_TURING_RETURN) == count - 1;
}

/* Classify changes in the existing per-core request counters. No
 * fuse selection or data is available to this observer. The load marker
 * denotes a call, not an authentication result. */
static inline void sx7a_turing_otp(SX7ATuring *t, uint8_t *page, unsigned cpu)
{
    if (!page || cpu >= 4) {
        return;
    }
    unsigned reads = sx7_get(page, SX7_OTP_COUNT + 16 * cpu + 8, 4);
    if (reads == t->otp_counts[cpu]) {
        return;
    }
    t->otp_counts[cpu] = reads;
    unsigned n = sx7a_turing_hits(page, SX7A_TURING_PREPARE);
    unsigned load = sx7a_turing_hits(page, SX7A_TURING_LOAD);
    unsigned input = sx7a_turing_hits(page, SX7A_TURING_INPUT);
    unsigned phase = 0;
    if (n && n <= SX7A_TURING_LIMIT && sx7a_turing_hits(page, SX7A_TURING_RETURN) == n - 1) {
        if (n == t->submitted + 1 && input == n - 1) {
            if (load == n - 1) {
                phase = 1; /* In helper, before load. */
            } else if (load == n) {
                phase = 2; /* After load call, before input. */
            }
        } else if (load == n && input == n) {
            if (n == t->submitted + 1) {
                phase = 3; /* In processing, before submission. */
                /* 0 = none, 1..4 = one read by that core, 5 = multiple. */
                t->otp_origin = t->otp_origin ? 5 : cpu + 1;
            } else if (n == t->submitted) {
                phase = 4; /* In processing, after submission. */
            }
        }
    }
    unsigned off = SX7A_TURING_OTP + phase * 4;
    sx7_put(page, off, 4, sx7_get(page, off, 4) + 1u);
}

static inline void sx7a_turing_record(SX7ATuring *t, uint8_t *page, unsigned result)
{
    if (t->submitted <= SX7A_TURING_LIMIT) {
        unsigned off = SX7A_TURING_TABLE + 8 + (t->submitted - 1) * 12;
        sx7_put(page, off + 4, 4, t->a);
        sx7_put(page, off + 8, 4, t->b);
        sx7_put(page, off, 4, t->owner | (t->slot << 8) |
                ((unsigned)t->signalled << 16) | (result << 24));
    }
    if (result != TURING_PENDING) {
        t->phase = TURING_IDLE;
    }
}

/* Return a mask to assert on a read or consume on its acknowledgment.
 * With the test disabled the mask is always zero, including on writes. */
static inline uint32_t sx7a_turing_access(SX7ATuring *t, uint8_t *page, uint32_t reg,
                                         unsigned size, bool write, unsigned cpu)
{
    if (!page || reg - SX7A_TURING_BASE >= 4096) {
        return 0;
    }
    unsigned off = reg - SX7A_TURING_BASE;
    bool word = size == 4 && cpu < 4;
    if (word && cpu == t->owner) {
        if (t->phase == TURING_POLL) {
            if (!write && reg == SX7A_POLL_A) {
                t->armed = t->armed && t->a == t->b;
                t->a++;
                if (t->armed && t->a == SX7A_TURING_ROUNDS &&
                    sx7a_turing_processing(page, t->submitted)) {
                    t->signalled = true;
                    sx7a_turing_record(t, page, TURING_PENDING);
                    return SX7A_TURING_EVENT;
                }
                return 0;
            }
            if (!write && reg == SX7A_POLL_B) {
                t->armed = t->armed && t->a == t->b + 1;
                t->b++;
                return 0;
            }
            if (!write && off == 0) {
                t->phase = TURING_SCAN;
                t->next = 4;
                return 0;
            }
            if (write && reg == SX7A_POLL_A) {
                t->phase = TURING_ACK;
                return t->signalled ? SX7A_TURING_EVENT : 0;
            }
        } else if (t->phase == TURING_SCAN && !write && off == t->next) {
            t->next += 4;
            if (t->next == 4096) {
                sx7a_turing_record(t, page, TURING_SCANNED);
            }
            return 0;
        } else if (t->phase == TURING_ACK && write && off == 0x3e8) {
            sx7a_turing_record(t, page, TURING_ACKED);
            return 0;
        }
    }
    if (t->phase != TURING_IDLE) {
        sx7a_turing_record(t, page, TURING_INTERRUPTED);
    }

    /* Match the entire observed nine-access prefix on a single core.
     * Bit 12 in this local table distinguishes a write from a read. */
    static const uint16_t prefix[] = {
        0x1800, 0x1804, 0x1808, 0x180c, 0x13e4, 0x1304, 0x1300, 0x0300, 0x1300
    };
    unsigned key = off | (write ? 4096 : 0);
    if (word && key == prefix[0]) {
        t->prefix = 1;
        t->owner = cpu;
    } else if (word && t->prefix && cpu == t->owner &&
               (key == prefix[t->prefix] || (t->prefix == 5 && key == 0x1308))) {
        if (t->prefix == 5) {
            t->slot = key == 0x1308;
        }
        if (++t->prefix == sizeof(prefix) / sizeof(prefix[0])) {
            t->prefix = 0;
            t->a = t->b = 0;
            t->phase = TURING_POLL;
            t->signalled = false;
            if (t->submitted != UINT32_MAX) {
                t->submitted++;
            }
            if (t->submitted <= SX7A_TURING_LIMIT) {
                sx7_put(page, SX7A_TURING_ORIGINS + t->submitted - 1, 1, t->otp_origin);
            }
            t->armed = t->otp_origin == cpu + 1 &&
                       sx7_get(page, SX7A_TURING_TABLE, 4) == SX7A_TURING_ROUNDS &&
                       sx7a_turing_processing(page, t->submitted);
            t->otp_origin = 0;
            sx7a_turing_record(t, page, TURING_PENDING);
            sx7_put(page, SX7A_TURING_TABLE + 4, 4, t->submitted);
        }
    } else {
        t->prefix = 0;
    }
    return 0;
}
#endif
