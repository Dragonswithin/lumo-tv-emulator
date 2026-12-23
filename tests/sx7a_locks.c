/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The locks that the three processors share (hardware/lumo-locks.h). Two
 * threads stand in for two processors. They compete for every lock and
 * count under it without any other protection. */
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#define qatomic_xchg(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#define qatomic_store_release(p, v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define le32_to_cpu(v) (v)
#define cpu_to_le32(v) (v)

#include "../hardware/lumo-locks.h"

#define LOCKS 28
#define ROUNDS 20000u

static const uint32_t banks[] = {0x15024068, 0x1001404c};
static uint32_t *registers;
static volatile unsigned counts[LOCKS];

static uint32_t *lock(unsigned n)
{
    uint32_t offset = (banks[n / 14] + 4 * (n % 14)) & 0x0fffffff;
    assert(sx7_lock_cell(offset));
    return registers + offset / 4;
}

static void *processor(void *unused)
{
    for (unsigned n = 0; n < LOCKS; n++) {
        for (unsigned round = 0; round < ROUNDS; round++) {
            while (!(sx7_lock_claim(lock(n)) & 1)) {
            }
            counts[n]++;
            sx7_lock_release(lock(n), 1);
        }
    }
    return unused;
}

int main(void)
{
    /* The words before and after each bank are mailboxes and plain words. */
    unsigned cells = 0;
    for (uint32_t offset = 0; offset < 0x10000000; offset += 4) {
        cells += sx7_lock_cell(offset);
    }
    assert(cells == LOCKS);
    registers = calloc(0x05025000, 1);
    assert(registers);

    /* A lock that nobody has set up reads as taken. */
    for (unsigned n = 0; n < LOCKS; n++) {
        assert(!sx7_lock_claim(lock(n)));
        sx7_lock_release(lock(n), 1);
    }
    /* Claims are independent, and a release makes room for one more. */
    for (unsigned n = 0; n < LOCKS; n++) {
        assert(sx7_lock_claim(lock(n)) == 1 && !sx7_lock_claim(lock(n)));
    }
    for (unsigned n = 0; n < LOCKS; n++) {
        sx7_lock_release(lock(n), 1);
        assert(sx7_lock_claim(lock(n)) == 1 && !sx7_lock_claim(lock(n)));
        sx7_lock_release(lock(n), 1);
    }

    pthread_t threads[2];
    for (unsigned i = 0; i < 2; i++) {
        assert(!pthread_create(&threads[i], NULL, processor, NULL));
    }
    for (unsigned i = 0; i < 2; i++) {
        assert(!pthread_join(threads[i], NULL));
    }
    for (unsigned n = 0; n < LOCKS; n++) {
        assert(counts[n] == 2 * ROUNDS && sx7_lock_claim(lock(n)) == 1);
    }
    free(registers);
    return 0;
}
