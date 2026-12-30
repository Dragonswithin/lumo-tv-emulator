/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional LE lab transport on the same USB control, interrupt and bulk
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
    unsigned links;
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
        {0x0406, 3, 0, 5}, {0x200d, 25, 26, 4}, {0x200e, 0, 26, 5},
        {0x2013, 14, 27, 2}, {0x2016, 2, 27, 5},
        {0x2019, 28, 28, 0}, {0x201a, 18, 28, 1}, {0x201b, 2, 28, 2},
    };
    for (unsigned i = 0; i < sizeof(links) / sizeof(*links); i++) {
        if (links[i].opcode != op) {
            continue;
        }
        if (p[2] != links[i].length ||
            !sx7_hci_put(&bus->outgoing, sx7_hci_epoch(bus), 1, p, n)) {
            stats->errors++;
            return false;
        }
        stats->commands++;
        if (op == 0x200d) {
            stats->history |= BT_CONNECT_REQUEST;
        }
        return true;
    }
    bool forward = op == 0x0c01 || op == 0x2001 || op == 0x2005 || op == 0x2006 ||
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
    } else if (op == 0x1002) {
        for (unsigned i = 0; i < sizeof(links) / sizeof(*links); i++) {
            bt->event[6 + links[i].octet] |= 1u << links[i].bit;
        }
    } else if (op == 0x2003) {
        bt->event[6] |= 1; /* LE encryption on the in-memory lab link */
    }
    return true;
}

static inline bool sx7_hci_acl_out(SX7Net *net, const uint8_t *p, unsigned n)
{
    if (n < 4 || n > 512 || lduw_le_p(p + 2) + 4u != n) {
        net->bluetooth.errors++;
        return false;
    }
    return sx7_hci_put(&net->hci.outgoing, sx7_hci_epoch(&net->hci), 2, p, n);
}

static inline bool sx7_hci_event(SX7HciPort *port, SX7Bluetooth *bt,
                                 SX7BluetoothStatus *s, const uint8_t *p, unsigned n)
{
    if (n < 2 || n != 2u + p[1] || (p[0] == 5 && n != 6) ||
        (p[0] == 0x3e && (n < 3 || (p[2] == 1 && n != 21) || (p[2] == 2 && n < 14)))) {
        s->errors++;
        return false;
    }
    if (p[0] == 0x3e) {
        if (p[2] == 1 && !p[3]) {
            port->links++;
            s->links++;
            s->state |= BT_PEER_LINK;
            s->history |= BT_PEER_LINK;
            if (p[6] == 1) {
                bt->advertising = false;
                s->state &= ~BT_ADVERTISING;
            }
        }
        if (!(bt->mask[7] & 0x20) || !p[2] || p[2] > 8 || !(bt->le_mask[0] & (1u << (p[2] - 1)))) {
            s->masked++;
            return false;
        }
        s->reports += p[2] == 2;
    } else if (p[0] == 5 && !p[2] && port->links) {
        if (!--port->links) {
            s->state &= ~BT_PEER_LINK;
        }
        s->drops++;
    }
    if (p[0] == 5 && !(bt->mask[0] & 0x10)) {
        s->masked++;
        return false;
    }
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
            (acl && (n < 5 || lduw_le_p(in->packet + 3) + 5u != n))) {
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
