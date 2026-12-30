/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Private, single-producer queues between the guest USB model and an
 * optional in-memory Bluetooth lab. Each record is one H4 packet. No addresses
 * or contents are copied to status counters, files or a host adapter. */
#ifndef LUMO_HCI_BUS_H
#define LUMO_HCI_BUS_H

#include <stdint.h>
#include <string.h>

enum { HCI_SLOTS = 64, HCI_PACKET = 1029 };

typedef struct {
    uint32_t epoch, size;
    uint8_t data[HCI_PACKET];
} SX7HciPacket;

typedef struct {
    uint32_t head, tail;
    SX7HciPacket slots[HCI_SLOTS];
} SX7HciQueue;

typedef struct {
    uint32_t enabled, epoch;
    SX7HciQueue outgoing, events, acl;
} SX7HciBus;

static inline uint32_t sx7_hci_epoch(const SX7HciBus *bus)
{
    return __atomic_load_n(&bus->epoch, __ATOMIC_ACQUIRE);
}

static inline int sx7_hci_pending(const SX7HciQueue *q)
{
    return __atomic_load_n(&q->head, __ATOMIC_ACQUIRE) != q->tail;
}

static inline int sx7_hci_space(const SX7HciQueue *q)
{
    return q->head - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE) < HCI_SLOTS;
}

static inline int sx7_hci_put(SX7HciQueue *q, uint32_t epoch, uint8_t type,
                              const uint8_t *p, unsigned n)
{
    if (!n || n >= HCI_PACKET || !sx7_hci_space(q)) {
        return 0;
    }
    SX7HciPacket *slot = &q->slots[q->head % HCI_SLOTS];
    slot->epoch = epoch;
    slot->size = n + 1;
    slot->data[0] = type;
    memcpy(slot->data + 1, p, n);
    __atomic_store_n(&q->head, q->head + 1, __ATOMIC_RELEASE);
    return 1;
}

/* Reset changes the epoch. Only consumers retire packets. A reset can race
 * a read, so leave packets for a later epoch alone. */
static inline unsigned sx7_hci_get(SX7HciQueue *q, uint32_t epoch, uint8_t *dest)
{
    while (sx7_hci_pending(q)) {
        SX7HciPacket *slot = &q->slots[q->tail % HCI_SLOTS];
        if ((int32_t)(slot->epoch - epoch) > 0) {
            return 0;
        }
        unsigned n = slot->epoch == epoch && slot->size <= HCI_PACKET ? slot->size : 0;
        memcpy(dest, slot->data, n);
        memset(slot, 0, sizeof(*slot));
        __atomic_store_n(&q->tail, q->tail + 1, __ATOMIC_RELEASE);
        if (n) {
            return n;
        }
    }
    return 0;
}
#endif
