/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Frame transport for a single virtual adapter. Each side writes only its
 * own producer and consumer counters, each in a single store. Not part of the
 * guest address space. */
#ifndef SX7_NET_H
#define SX7_NET_H
#include "lumo-hci-bus.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define SX7_MTU 1518
#define SX7_SLOTS 128
#define SX7_NET_SIZE (1024u * 1024u)

typedef struct {
    uint16_t size;
    uint8_t bytes[SX7_MTU];
} SX7Packet;

typedef struct {
    uint32_t head, tail;
    SX7Packet packet[SX7_SLOTS];
} SX7Frames;

/* Observation only. Never export HCI payloads or radio identifiers. */
typedef struct {
    uint32_t configured, commands, events, errors, state;
    /* Sticky until main-board power loss. Short radio windows can fit
     * entirely between two display samples or end with a USB reset. */
    uint32_t history;
    /* First distinct HCI command shapes seen in this power interval.
     * Save only opcode, parameter length and result. No packet contents. */
    uint32_t requests[64];
    /* Settings used at the last successful LE scan start, in 625 us units.
     * A host can stop and restart the receiver between two UI samples. */
    uint32_t scan_starts, scan_interval, scan_window, active_scan, filter_duplicates;
    uint32_t beacon, reports;
    /* Virtual phone only. ATT shape is method, PDU size, category of
     * the accessed attribute. No peer addresses or value bytes. */
    uint32_t links, drops, unmatched, masked, ignored, att_count;
    uint32_t service, declarations, descriptors, boundary, last_access;
} SX7BluetoothStatus;

typedef struct {
    uint32_t active, tx, rx, missed, invalid, phy_reads, irq_count, resets;
    uint32_t packets, filtered, replies, dhcp, dns, outbound, inbound, tcp;
    SX7Frames to_host, to_device;
    uint32_t scans, associated, events;
    SX7BluetoothStatus bluetooth;
    SX7HciBus hci;
} SX7Net;
_Static_assert(sizeof(SX7Net) <= SX7_NET_SIZE, "Virtual adapter exceeds the lab buffer");

static inline bool sx7_connected(const SX7Net *link)
{
    return __atomic_load_n(&link->active, __ATOMIC_ACQUIRE) == 1;
}

static inline void sx7_drain(SX7Frames *frames)
{
    uint32_t head = __atomic_load_n(&frames->head, __ATOMIC_ACQUIRE);
    __atomic_store_n(&frames->tail, head, __ATOMIC_RELEASE);
}

static inline uint32_t sx7_lan_sum(const uint8_t *data, unsigned size)
{
    uint32_t sum = 0;
    for (; size >= 2; size -= 2, data += 2) {
        sum += (data[0] << 8) | data[1];
    }
    return sum + (size ? data[0] << 8 : 0);
}

static inline void sx7_lan_check(uint8_t *where, uint32_t sum)
{
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    where[0] = (~sum >> 8) & 0xff;
    where[1] = ~sum & 0xff;
}

/* Checksum insertion control on enhanced transmit descriptors. Keep the
 * guest's partially checksummed buffer untouched, as the MAC would. */
static inline void sx7_lan_checksums(uint8_t *frame, unsigned length, unsigned mode)
{
    if (!mode || length < 34 || frame[12] != 8 || frame[13] || frame[14] != 0x45) {
        return;
    }
    uint8_t *ip = frame + 14;
    unsigned size = (ip[2] << 8) | ip[3];
    if (size < 20 || size > length - 14) {
        return;
    }
    ip[10] = ip[11] = 0;
    sx7_lan_check(ip + 10, sx7_lan_sum(ip, 20));
    if (mode == 1 || (ip[6] & 0x3f) || ip[7]) {
        return;
    }
    size -= 20;
    uint8_t *segment = ip + 20;
    uint8_t *sum;
    if (ip[9] == 6 && size >= 20) {
        sum = segment + 16;
    } else if (ip[9] == 17 && size >= 8) {
        sum = segment + 6;
    } else {
        return;
    }
    uint32_t pseudo = 0;
    if (mode == 3) {
        sum[0] = sum[1] = 0;
        pseudo = sx7_lan_sum(ip + 12, 8) + ip[9] + size;
    }
    sx7_lan_check(sum, sx7_lan_sum(segment, size) + pseudo);
    if (ip[9] == 17 && !sum[0] && !sum[1]) {
        sum[0] = sum[1] = 0xff;
    }
}

static inline bool sx7_enqueue(SX7Frames *frames, const void *data, size_t length)
{
    uint32_t head = __atomic_load_n(&frames->head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&frames->tail, __ATOMIC_ACQUIRE);
    if (head - tail >= SX7_SLOTS || length < 14 || length > SX7_MTU) {
        return false;
    }
    SX7Packet *packet = &frames->packet[head % SX7_SLOTS];
    packet->size = length;
    memcpy(packet->bytes, data, length);
    __atomic_store_n(&frames->head, head + 1, __ATOMIC_RELEASE);
    return true;
}

/* A ring never holds more frames than it has slots. More means that the
 * producer's counter was read halfway, which happens if it is not written in
 * one store (Python's struct.pack_into clears the bytes first). Taking a frame
 * then would move the tail past the head, and all slots would arrive again and
 * again. The next call sees the finished counter. */
static inline bool sx7_dequeue(SX7Frames *frames, SX7Packet *packet)
{
    uint32_t tail = __atomic_load_n(&frames->tail, __ATOMIC_RELAXED);
    uint32_t waiting = __atomic_load_n(&frames->head, __ATOMIC_ACQUIRE) - tail;
    if (!waiting || waiting > SX7_SLOTS) {
        return false;
    }
    SX7Packet *p = &frames->packet[tail % SX7_SLOTS];
    uint16_t size = p->size;
    bool valid = size >= 14 && size <= SX7_MTU;
    if (valid) {
        packet->size = size;
        memcpy(packet->bytes, p->bytes, size);
    }
    __atomic_store_n(&frames->tail, tail + 1, __ATOMIC_RELEASE);
    return valid;
}
#endif
