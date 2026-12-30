/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional dual-mode lab transport on the same USB control, interrupt and bulk
 * endpoints as the standalone controller. No physical HCI transport. */
#ifndef LUMO_HCI_H
#define LUMO_HCI_H
#include "lumo-bluetooth.h"

typedef struct {
    uint8_t packet[HCI_PACKET];
    unsigned pos, size;
} SX7HciIn;

typedef struct {
    SX7HciIn event, acl;
    /* HCI connection handles are 12 bits. Credits are shared across all
     * handles on each transport. Packet counts do not measure link counts. */
    struct { uint8_t pool, pending; } handle[4096];
    unsigned links, used[3];
} SX7HciPort;

static inline void sx7_hci_reset(SX7HciPort *port, SX7Net *net)
{
    memset(port, 0, sizeof(*port));
    __atomic_add_fetch(&net->hci.epoch, 1, __ATOMIC_RELEASE);
}

static inline bool sx7_hci_command(SX7HciPort *port, SX7Bluetooth *bt, SX7Net *net,
                                   const uint8_t *p, unsigned n)
{
    SX7BluetoothStatus *stats = &net->bluetooth;
    SX7HciBus *bus = &net->hci;
    if (!bus->enabled) {
        return sx7_bt_command(bt, stats, p, n);
    }
    if (n < 3 || n != p[2] + 3u || bt->size) {
        stats->errors++;
        return false;
    }
    unsigned op = lduw_le_p(p);
    /* The TV host handles SMP. Only link operations need the virtual
     * controller. Retain native answers and validation for local commands. */
    static const SX7BtCommand links[] = {
        /* Inquiry, ACL links, remote information, SSP and encryption. */
        {0x0401, 5, 0, 0}, {0x0402, 0, 0, 1}, {0x0405, 13, 0, 4}, {0x0406, 3, 0, 5},
        {0x0409, 7, 1, 0}, {0x040a, 7, 1, 1}, {0x040b, 22, 1, 2}, {0x040c, 6, 1, 3},
        {0x0411, 2, 1, 7}, {0x0413, 3, 2, 0}, {0x0419, 10, 2, 3}, {0x041b, 2, 2, 5},
        {0x041c, 3, 2, 6}, {0x041d, 2, 2, 7}, {0x042b, 9, 18, 7}, {0x042c, 6, 19, 0},
        {0x042d, 6, 19, 1}, {0x0434, 7, 20, 3}, {0x0c45, 1, 12, 7},
        {0x0c52, 241, 17, 1}, {0x0c7a, 1, 32, 3}, {0x1408, 2, 20, 4},
        {0x200d, 25, 26, 4}, {0x200e, 0, 26, 5},
        {0x2013, 14, 27, 2}, {0x2016, 2, 27, 5},
        {0x2019, 28, 28, 0}, {0x201a, 18, 28, 1}, {0x201b, 2, 28, 2},
    };
    for (unsigned i = 0; i < sizeof(links) / sizeof(*links); i++) {
        if (links[i].opcode != op || !sx7_bt_supported(&links[i])) {
            continue;
        }
        if (p[2] != links[i].length ||
            !sx7_hci_put(&bus->outgoing, sx7_hci_epoch(bus), 1, p, n)) {
            stats->errors++;
            return false;
        }
        stats->commands++;
        if (op == 0x0401) {
            stats->history |= BT_INQUIRY_REQUEST;
        }
        if (op == 0x200d || op == 0x0405) {
            stats->history |= BT_CONNECT_REQUEST;
        }
        return true;
    }
    bool forward = op == 0x0c01 || op == 0x0c13 || op == 0x0c1a || op == 0x0c24 ||
                   op == 0x0c56 || op == 0x2001 || op == 0x2005 || op == 0x2006 ||
                   (op >= 0x2008 && op <= 0x200c) || (op >= 0x2010 && op <= 0x2012);
    if (forward && !sx7_hci_space(&bus->outgoing)) {
        stats->errors++;
        return false;
    }
    if (!sx7_bt_command(bt, stats, p, n)) {
        return false;
    }
    if (port->links) {
        stats->state |= BT_PEER_LINK;
    }
    if (bt->event[5]) {
        return true;
    }
    if (forward) {
        /* The backend sends its own Command Complete. */
        bt->size = 0;
        return sx7_hci_put(&bus->outgoing, sx7_hci_epoch(bus), 1, p, n);
    }
    if (op == 0x0c03) {
        sx7_hci_reset(port, net);
        stats->state = 0;
    }
    return true;
}

enum { SX7_ACL_CLASSIC = 1, SX7_ACL_LE = 2 };
enum { SX7_ACL_ERROR = -1, SX7_ACL_BUSY = 0, SX7_ACL_OK = 1 };

/* One EHCI bulk transfer can span several 512-byte USB packets. Queue
 * only whole ACL packets, with separate pools as measured by 1005/2002. */
static inline int sx7_hci_acl_out(SX7HciPort *port, SX7Net *net, const uint8_t *p, unsigned n)
{
    unsigned handle = n >= 4 ? lduw_le_p(p) & 0xfff : 0;
    unsigned pool = port->handle[handle].pool;
    unsigned bytes = pool == SX7_ACL_LE ? BT_LE_BYTES : BT_ACL_BYTES;
    unsigned credits = pool == SX7_ACL_LE ? BT_LE_COUNT : BT_ACL_COUNT;
    if (!pool || n < 4 || n > bytes + 4 || lduw_le_p(p + 2) + 4u != n) {
        net->bluetooth.errors++;
        return SX7_ACL_ERROR;
    }
    if (port->used[pool] >= credits ||
        !sx7_hci_put(&net->hci.outgoing, sx7_hci_epoch(&net->hci), 2, p, n)) {
        return SX7_ACL_BUSY;
    }
    port->used[pool]++;
    port->handle[handle].pending++;
    return SX7_ACL_OK;
}

static inline void sx7_hci_complete(SX7HciPort *port, unsigned handle, unsigned count)
{
    unsigned pool = port->handle[handle].pool;
    unsigned done = MIN(count, port->handle[handle].pending);
    port->handle[handle].pending -= done;
    port->used[pool] -= done;
}

static inline bool sx7_hci_event(SX7HciPort *port, SX7Bluetooth *bt,
                                 SX7BluetoothStatus *s, const uint8_t *p, unsigned n)
{
    if (n < 2 || n != 2u + p[1] || (p[0] == 3 && n != 13) || (p[0] == 5 && n != 6) ||
        (p[0] == 0x13 && (n < 3 || n != 3u + 4u * p[2])) ||
        (p[0] == 0x3e && (n < 3 || (p[2] == 1 && n != 21) || (p[2] == 2 && n < 14)))) {
        s->errors++;
        return false;
    }
    if ((p[0] == 3 && !p[2] && p[11] == 1) || (p[0] == 0x3e && p[2] == 1 && !p[3])) {
        unsigned handle = lduw_le_p(p + (p[0] == 3 ? 3 : 4)) & 0xfff;
        if (port->handle[handle].pool) {
            s->errors++;
            return false;
        }
        port->handle[handle].pool = p[0] == 3 ? SX7_ACL_CLASSIC : SX7_ACL_LE;
        port->links++;
        s->links++;
        s->state |= BT_PEER_LINK;
        s->history |= BT_PEER_LINK;
        if (p[0] == 0x3e && p[6] == 1) {
            bt->advertising = false;
            s->state &= ~BT_ADVERTISING;
        }
    }
    if (p[0] == 0x3e) {
        if (!p[2] || p[2] > 8 || !(bt->le_mask[0] & (1u << (p[2] - 1)))) {
            s->masked++;
            return false;
        }
    } else if (p[0] == 0x13) {
        for (unsigned i = 0; i < p[2]; ++i) {
            unsigned handle = lduw_le_p(p + 3 + 4 * i) & 0xfff;
            sx7_hci_complete(port, handle, lduw_le_p(p + 5 + 4 * i));
        }
    } else if (p[0] == 5 && !p[2]) {
        unsigned handle = lduw_le_p(p + 3) & 0xfff;
        if (!port->handle[handle].pool) {
            s->errors++;
            return false;
        }
        sx7_hci_complete(port, handle, port->handle[handle].pending);
        port->handle[handle].pool = 0;
        if (!--port->links) {
            s->state &= ~BT_PEER_LINK;
        }
        s->drops++;
    }
    /* Command Complete, Command Status and Number Of Completed Packets
     * are flow control and cannot be masked. */
    unsigned bit = p[0] - 1u;
    if (bit < 64 && p[0] != 0x0e && p[0] != 0x0f && p[0] != 0x13 &&
        !(bt->mask[bit / 8] & (1u << (bit % 8)))) {
        s->masked++;
        return false;
    }
    s->reports += p[0] == 0x3e && p[2] == 2;
    return true;
}

/* A native Command Complete can arrive between two 16-byte interrupt
 * transfers. Always finish the event in progress before starting another. */
static inline unsigned sx7_hci_read(SX7HciPort *port, SX7Bluetooth *bt, SX7Net *net,
                                    bool acl, uint8_t *dest, size_t capacity)
{
    SX7HciIn *in = acl ? &port->acl : &port->event;
    SX7HciBus *bus = &net->hci;
    if (!acl && !in->size && (bt->size || !bus->enabled)) {
        return sx7_bt_read(bt, &net->bluetooth, dest, capacity);
    }
    while (!in->size) {
        unsigned n = sx7_hci_get(acl ? &bus->acl : &bus->events, sx7_hci_epoch(bus), in->packet);
        if (!n) {
            return 0;
        }
        if (in->packet[0] != (acl ? 2 : 4) ||
            (acl && (n < 5 || n > BT_ACL_BYTES + 5 || lduw_le_p(in->packet + 3) + 5u != n))) {
            net->bluetooth.errors++;
            continue;
        }
        if (!acl && !sx7_hci_event(port, bt, &net->bluetooth, in->packet + 1, n - 1)) {
            continue;
        }
        in->size = n;
        in->pos = 1; /* USB endpoint selects the packet type */
    }
    unsigned take = MIN(capacity, in->size - in->pos);
    memcpy(dest, in->packet + in->pos, take);
    in->pos += take;
    if (in->pos == in->size) {
        memset(in, 0, sizeof(*in));
        net->bluetooth.events += !acl;
    }
    return take;
}
#endif
