/* SPDX-License-Identifier: GPL-2.0-or-later */
/* USB HCI with an in-memory controller. No QEMU or host radio required. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define qatomic_load_acquire(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)
static uint16_t lduw_le_p(const uint8_t *p) { return p[0] | p[1] << 8; }
static void stw_le_p(uint8_t *p, uint16_t n) { p[0] = n; p[1] = n >> 8; }
static int qemu_guest_getrandom(void *p, size_t n, void *err)
{
    (void)p; (void)n; (void)err;
    return -1;
}

#include "../hardware/lumo-hci.h"

static SX7Net net;
static SX7HciPort port;
static SX7Bluetooth bt;
static uint8_t out[HCI_PACKET];
static const uint8_t report[] = {
    0x3e, 15, 2, 1, 0, 0, 6, 5, 4, 3, 2, 1, 3, 2, 1, 6, 0xc0
};
static const uint8_t acl[] = { 1, 0x20, 4, 0, 0, 0, 4, 0 };

static void start(bool enabled)
{
    memset(&net, 0, sizeof(net));
    net.hci.enabled = enabled;
    sx7_hci_reset(&port, &net);
    sx7_bt_reset(&bt, &net.bluetooth);
}

static void event(const uint8_t *p, unsigned n)
{
    assert(sx7_hci_put(&net.hci.events, net.hci.epoch, 4, p, n));
}

static unsigned interrupt(unsigned capacity)
{
    return sx7_hci_read(&port, &bt, &net, false, out, capacity);
}

static void local(uint16_t op, unsigned size)
{
    uint8_t command[] = { op, op >> 8, 0 };
    assert(sx7_hci_command(&port, &bt, &net, command, sizeof(command)));
    assert(interrupt(sizeof(out)) == size && out[0] == 0x0e);
    assert(lduw_le_p(out + 3) == op && out[5] == 0);
}

static void queue(void)
{
    SX7HciQueue *q = &net.hci.outgoing;
    q->head = q->tail = UINT32_MAX - 2;
    assert(!sx7_hci_put(q, 0, 2, out, 0));
    assert(!sx7_hci_put(q, 0, 2, out, HCI_PACKET));
    for (uint8_t i = 0; i < HCI_SLOTS; i++) {
        assert(sx7_hci_put(q, i ? 0 : UINT32_MAX, 2, &i, 1));
    }
    assert(!sx7_hci_put(q, 0, 2, out, 1));
    assert(!sx7_hci_get(q, UINT32_MAX - 1, out)); /* future reset */
    for (unsigned i = 1; i < HCI_SLOTS; i++) {
        assert(sx7_hci_get(q, 0, out) == 2 && out[0] == 2 && out[1] == i);
    }
    assert(!sx7_hci_pending(q));
}

static void malformed(void)
{
    start(true);
    uint8_t cancel[] = { 0x0e, 0x20, 1, 0 };
    assert(!sx7_hci_command(&port, &bt, &net, cancel, 2));
    assert(!sx7_hci_command(&port, &bt, &net, cancel, 3));
    assert(!sx7_hci_command(&port, &bt, &net, cancel, 4));
    assert(sx7_hci_acl_out(&port, &net, acl, 3) == SX7_ACL_ERROR);
    assert(sx7_hci_acl_out(&port, &net, acl, sizeof(acl) - 1) == SX7_ACL_ERROR);
    assert(!sx7_hci_pending(&net.hci.outgoing));
    bt.mask[7] = 0x20;
    event(report, sizeof(report) - 1);
    event((uint8_t[]){ 0x3e, 1, 1 }, 3);
    event((uint8_t[]){ 0x3e, 1, 2 }, 3);
    assert(sx7_hci_put(&net.hci.events, net.hci.epoch, 2, report, sizeof(report)));
    assert(!interrupt(sizeof(out)) && !net.bluetooth.reports && !port.links);
    assert(sx7_hci_put(&net.hci.acl, net.hci.epoch, 2, acl, sizeof(acl) - 1));
    assert(!sx7_hci_read(&port, &bt, &net, true, out, sizeof(out)));
}

static void interleave(void)
{
    start(true);
    event(report, sizeof(report));
    assert(!interrupt(16) && net.bluetooth.masked == 1);
    bt.mask[7] = 0x20;
    bt.le_mask[0] &= ~2;
    event(report, sizeof(report));
    assert(!interrupt(16) && net.bluetooth.masked == 2);
    bt.le_mask[0] |= 2;
    event(report, sizeof(report));
    assert(interrupt(16) == 16 && !memcmp(out, report, 16));
    const uint8_t version[] = { 1, 0x10, 0 };
    assert(sx7_hci_command(&port, &bt, &net, version, 3));
    assert(interrupt(16) == 1 && out[0] == report[16]);
    assert(interrupt(16) == 14 && out[0] == 0x0e && lduw_le_p(out + 3) == 0x1001);
    assert(net.bluetooth.reports == 1 && net.bluetooth.events == 2);

    uint32_t epoch = net.hci.epoch;
    event(report, sizeof(report));
    assert(interrupt(16) == 16);
    assert(sx7_hci_put(&net.hci.acl, epoch, 2, acl, sizeof(acl)));
    assert(sx7_hci_read(&port, &bt, &net, true, out, 3) == 3 && !memcmp(out, acl, 3));
    event((uint8_t[]){ 0x0e, 4, 1, 0x0e, 0x20, 0 }, 6); /* stale after reset */
    local(0x0c03, 6);
    assert(net.hci.epoch == epoch + 1 && !interrupt(16));
    assert(!sx7_hci_read(&port, &bt, &net, true, out, sizeof(out)));
}

static void links(void)
{
    start(true);
    bt.mask[7] = 0x20;
    for (int i = 1; i <= 2; i++) {
        uint8_t connected[21] = { 0x3e, 19, 1, 0, i };
        event(connected, sizeof(connected));
        assert(interrupt(sizeof(out)) == 21);
    }
    assert(net.bluetooth.links == 2);
    uint8_t cancel[] = { 0x0e, 0x20, 0 };
    assert(sx7_hci_command(&port, &bt, &net, cancel, 3));
    assert(sx7_hci_acl_out(&port, &net, acl, sizeof(acl)) == SX7_ACL_OK);
    assert(sx7_hci_get(&net.hci.outgoing, net.hci.epoch, out) == 4);
    assert(out[0] == 1 && !memcmp(out + 1, cancel, 3));
    assert(sx7_hci_get(&net.hci.outgoing, net.hci.epoch, out) == 1 + sizeof(acl));
    assert(out[0] == 2 && !memcmp(out + 1, acl, sizeof(acl)));
    event((uint8_t[]){ 5, 4, 0, 1, 0, 0x13 }, 6);
    assert(interrupt(16) == 6);
    local(0x1001, 14);
    assert(net.bluetooth.state & BT_PEER_LINK);
    bt.mask[0] &= ~0x10;
    event((uint8_t[]){ 5, 4, 0, 2, 0, 0x13 }, 6);
    assert(!interrupt(16) && net.bluetooth.drops == 2);
    assert(!(net.bluetooth.state & BT_PEER_LINK));
}

static void classic(void)
{
    const uint8_t inquiry[] = {1, 4, 5, 0x33, 0x8b, 0x9e, 1, 0};
    uint8_t connected[13] = {3, 11, 0, 1, [11] = 1};
    start(false);
    local(0x1002, 70);
    assert(out[6] & 1); /* measured bitmap also in standalone mode */
    start(true);
    local(0x1002, 70);
    assert((out[6] & 0x33) == 0x33 && (out[6 + 19] & 3) == 3);
    local(0x1003, 14);
    assert((out[6 + 3] & 0x40) && (out[6 + 6] & 1));
    assert(sx7_hci_command(&port, &bt, &net, inquiry, sizeof(inquiry)));
    assert(sx7_hci_get(&net.hci.outgoing, net.hci.epoch, out) == 1 + sizeof(inquiry));
    assert(out[0] == 1 && !memcmp(out + 1, inquiry, sizeof(inquiry)));
    event((uint8_t[]){3, 1, 0}, 3);
    assert(!interrupt(16) && net.bluetooth.errors == 1 && !port.links);
    connected[2] = 4;
    event(connected, sizeof(connected));
    assert(interrupt(16) == 13 && !port.links);
    connected[2] = 0;
    event(connected, sizeof(connected));
    assert(interrupt(16) == 13 && port.links == 1);
    bt.mask[0] &= ~4;
    connected[3] = 2;
    event(connected, sizeof(connected));
    assert(!interrupt(16) && port.links == 2 && net.bluetooth.masked == 1);
    local(0x0c03, 6);
    assert(!port.links && !(net.bluetooth.state & BT_PEER_LINK));
}

static void measured(void)
{
    static const struct { uint16_t op; uint8_t length, payload[64]; } reads[] = {
        {0x1001, 8, {0x07, 0x54, 0x00, 0x07, 0x0f, 0x00, 0x04, 0x23}},
        {0x1002, 64, {0xff, 0xff, 0xff, 0x03, 0xcc, 0xff, 0xef, 0xff,
                      0xff, 0xff, 0xec, 0x1f, 0xf2, 0x0f, 0xe8, 0xfe,
                      0x3f, 0xf7, 0x8f, 0xff, 0x1c, 0x00, 0x04, 0x00,
                      0x61, 0xf7, 0xff, 0xff, 0x7f, 0xf8, 0xff, 0xff,
                      0xff, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
        {0x1003, 8, {0xbf, 0xfe, 0xcf, 0xfe, 0xdb, 0xff, 0x7b, 0x87}},
        {0x1005, 7, {0xfd, 0x03, 0x40, 0x08, 0x00, 0x01, 0x00}},
        {0x2002, 3, {0x1b, 0x00, 0x0f}},
        {0x2003, 8, {0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
        {0x201c, 8, {0xff, 0xff, 0xff, 0xff, 0xff, 0x03, 0x00, 0x00}},
    };
    for (unsigned lab = 0; lab <= 1; ++lab) {
        start(lab);
        for (unsigned i = 0; i < sizeof(reads) / sizeof(*reads); ++i) {
            local(reads[i].op, reads[i].length + 6);
            assert(!memcmp(out + 6, reads[i].payload, reads[i].length));
        }
        for (unsigned privacy = 0; privacy < 2; ++privacy) {
            uint8_t cmd[] = {0x2d + privacy, 0x20, 1 + privacy, 0, 0};
            assert(sx7_hci_command(&port, &bt, &net, cmd, 4 + privacy));
            assert(interrupt(16) == 6 && out[0] == 0x0e && out[5] == BT_UNKNOWN_COMMAND);
            assert(lduw_le_p(out + 3) == 0x202d + privacy && !sx7_hci_pending(&net.hci.outgoing));
        }
    }
}

static void credits(void)
{
    start(true);
    bt.mask[7] = 0x20;
    event((uint8_t[]){3, 11, 0, 7, [11] = 1, 0}, 13);
    assert(interrupt(16) == 13);
    for (unsigned i = 1; i <= 2; ++i) {
        uint8_t connected[21] = {0x3e, 19, 1, 0, i};
        event(connected, sizeof(connected));
        assert(interrupt(sizeof(out)) == 21);
    }
    uint8_t big[1026] = {7, 0x20, 0xfd, 3};
    uint8_t small[32] = {1, 0x20, 27, 0};
    for (int i = 0; i < 8; ++i) {
        assert(sx7_hci_acl_out(&port, &net, big, 1025) == SX7_ACL_OK);
    }
    assert(sx7_hci_acl_out(&port, &net, big, 1025) == SX7_ACL_BUSY);
    for (int i = 0; i < 15; ++i) {
        small[0] = 1 + i % 2;
        assert(sx7_hci_acl_out(&port, &net, small, 31) == SX7_ACL_OK);
    }
    assert(sx7_hci_acl_out(&port, &net, small, 31) == SX7_ACL_BUSY);
    /* Invalid completion must never free a credit. */
    event((uint8_t[]){0x13, 1, 1}, 3);
    assert(!interrupt(16) && sx7_hci_acl_out(&port, &net, big, 1025) == SX7_ACL_BUSY);
    event((uint8_t[]){0x13, 9, 2, 7, 0, 1, 0, 2, 0, 1, 0}, 11);
    assert(interrupt(16) == 11);
    assert(sx7_hci_acl_out(&port, &net, big, 1025) == SX7_ACL_OK);
    assert(sx7_hci_acl_out(&port, &net, small, 31) == SX7_ACL_OK);
    assert(sx7_hci_acl_out(&port, &net, small, 31) == SX7_ACL_BUSY);
    small[2]++;
    big[2]++;
    assert(sx7_hci_acl_out(&port, &net, big, 1026) == SX7_ACL_ERROR);
    assert(sx7_hci_acl_out(&port, &net, small, 32) == SX7_ACL_ERROR);
    event((uint8_t[]){5, 4, 0, 7, 0, 0x13}, 6);
    assert(interrupt(16) == 6 && !port.used[SX7_ACL_CLASSIC] && port.used[SX7_ACL_LE] == 15);
    assert(sx7_hci_acl_out(&port, &net, big, 1025) == SX7_ACL_ERROR);
    local(0x0c03, 6);
    assert(!port.used[SX7_ACL_LE] && !port.links);
}

int main(void)
{
    /* Standalone beacon and phone endpoints are covered by sx7a_network.c. */
    (void)sx7_bt_beacon;
    (void)sx7_peer_in;
    (void)sx7_peer_out;
    queue();
    malformed();
    interleave();
    links();
    classic();
    measured();
    credits();
    return 0;
}
