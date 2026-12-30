/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the virtual Ethernet, Wi-Fi and Bluetooth adapters without opening any
 * sockets. tests/sx7a_router.c covers the filter of the router behind them. */
#define _GNU_SOURCE
#include <stdlib.h>
#include "../native/router-policy.h"
#include <assert.h>
#include <stddef.h>
#include <endian.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define cpu_to_le32 htole32
#define le32_to_cpu le32toh
#define qatomic_store_release(p, n) __atomic_store_n(p, n, __ATOMIC_RELEASE)
#define qatomic_load_acquire(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)
#define MiB SX7_NET_SIZE
#define QEMU_CLOCK_VIRTUAL 1
typedef unsigned qemu_irq;
typedef struct { int next; } QEMUTimer;
static QEMUTimer timer;
static SX7Net link_state;
static bool interrupt;
static void qemu_set_irq(qemu_irq irq, bool on)
{
    assert(irq == 61);
    interrupt = on;
}
static int qemu_clock_get_ms(int clock)
{
    assert(clock == 1);
    return 10;
}
static QEMUTimer *timer_new_ms(int clock, void (*tick)(void *), void *arg)
{
    assert(clock == 1 && tick && arg);
    return &timer;
}
static void timer_mod(QEMUTimer *t, int at)
{
    t->next = at;
}
static bool object_resolve_path(const char *path, void *unused)
{
    assert(!unused);
    return !strcmp(path, "/objects/sx7lan");
}
static void *sx7_backend(const char *path, unsigned size)
{
    assert(object_resolve_path(path, NULL) && size == SX7_NET_SIZE);
    return &link_state;
}

#define STORE(name, type, serialize) \
    static void name(void *dst, type v) { type tmp = serialize(v); memcpy(dst, &tmp, sizeof(tmp)); }
STORE(stl_le_p, uint32_t, htole32)
STORE(stl_be_p, uint32_t, htobe32)
STORE(stw_le_p, uint16_t, htole16)
STORE(stw_be_p, uint16_t, htobe16)

static uint32_t ldl_le_p(const void *src)
{
    uint32_t value;
    memcpy(&value, src, 4);
    return le32toh(value);
}
static uint16_t lduw_le_p(const void *src)
{
    uint16_t value;
    memcpy(&value, src, 2);
    return le16toh(value);
}

#include "../hardware/lumo-gmac.h"

static bool fail_entropy;
static int qemu_guest_getrandom(void *buffer, size_t len, void *error)
{
    assert(!error && len == 8);
    memset(buffer, 0xa7, len);
    return fail_entropy ? -1 : 0;
}

#include "../hardware/lumo-wifi.h"

static void queues(void)
{
    assert(offsetof(SX7Net, scans) == 389200);
    assert(offsetof(SX7Net, bluetooth) == 389212);
    assert(offsetof(SX7BluetoothStatus, requests) == 24 && offsetof(SX7BluetoothStatus, scan_starts) == 280);
    assert(offsetof(SX7BluetoothStatus, beacon) == 300 && offsetof(SX7BluetoothStatus, links) == 308);
    assert(offsetof(SX7BluetoothStatus, last_access) == 348 && sizeof(SX7BluetoothStatus) == 352);
    SX7Frames *q = &link_state.to_host;
    q->head = q->tail = UINT32_MAX - 2;
    SX7Packet packet = {0};
    assert(!sx7_enqueue(q, packet.bytes, 13));
    assert(!sx7_enqueue(q, packet.bytes, SX7_MTU + 1));
    for (unsigned i = 0; i < SX7_SLOTS; i++) {
        packet.bytes[0] = i;
        assert(sx7_enqueue(q, packet.bytes, SX7_MTU));
    }
    assert(!sx7_enqueue(q, packet.bytes, 64));
    for (unsigned i = 0; i < SX7_SLOTS; i++) {
        assert(sx7_dequeue(q, &packet) && packet.size == SX7_MTU && packet.bytes[0] == i);
    }
    assert(!sx7_dequeue(q, &packet));
    q->packet[q->head++ % SX7_SLOTS].size = UINT16_MAX;
    assert(!sx7_dequeue(q, &packet) && q->head == q->tail);
    /* A producer that clears its counter before it writes the new one must
     * not make the ring start over. */
    q->head = q->tail = 0x12b;
    packet.bytes[0] = 77;
    assert(sx7_enqueue(q, packet.bytes, 60));
    for (unsigned partial = 0; partial <= 0x100; partial += 0x100) {
        q->head = partial;
        assert(!sx7_dequeue(q, &packet) && q->tail == 0x12b);
    }
    q->head = 0x12c;
    assert(sx7_dequeue(q, &packet) && packet.bytes[0] == 77 && !sx7_dequeue(q, &packet) && q->tail == 0x12c);
}

static SX7Packet sample(void)
{
    SX7Packet p = {.size = 45};
    uint8_t *ip = p.bytes + 14;
    stw_be_p(p.bytes + 12, 0x800);
    ip[0] = 0x45;
    stw_be_p(ip + 2, 31);
    ip[8] = 64;
    ip[9] = 17;
    stl_be_p(ip + 12, GUEST);
    stl_be_p(ip + 16, RESOLVER);
    stw_be_p(ip + 20, 32100);
    stw_be_p(ip + 22, 53);
    stw_be_p(ip + 24, 11);
    memcpy(ip + 28, "lab", 3);
    return p;
}

static void ethernet(void)
{
    uint32_t memory[4096] = {0};
    uint8_t *ram = (uint8_t *)memory;
    SX7GMAC s = {0};
    qemu_irq irqs[32] = {[61 - 32] = 61};
    sx7_lan_init(&s, ram, irqs);
    assert(s.link == &link_state && timer.next == 11);
    assert(!sx7_lan_ram(&s, 0, 1, PMAN_READ) && !sx7_lan_ram(&s, 0x5ffffffc, 32, PMAN_READ));
    assert(!sx7_lan_ram(&s, 0x60000000, 1, PMAN_READ) && !sx7_lan_ram(&s, 0xbffffffc, 8, PMAN_READ));
    assert(!sx7_lan_ram(&s, LAN_BASE, 4, PMAN_READ) && !sx7_lan_ram(&s, UINT32_MAX, 2, PMAN_READ));
#define OUT(reg, val) sx7_lan_access(&s, LAN_BASE + reg, val, true)
#define IN(reg) sx7_lan_access(&s, LAN_BASE + reg, 0, false)
    OUT(MII_COMMAND, 0x41);
    assert(!(IN(MII_DATA) & 0x24));
    s.link->active = 1;
    OUT(MII_COMMAND, 0x41);
    assert((IN(MII_DATA) & 0x24) == 0x24);
    OUT(MII_COMMAND, 0x841);
    assert(IN(MII_DATA) == 0xffff);
    SX7Packet p = sample();
    uint32_t *tx = memory + 32, *rx = memory + 64;
    memcpy(ram + 1024, p.bytes, p.size);
    tx[0] = htole32(0xf0e00000u);
    tx[1] = htole32(p.size);
    tx[2] = htole32(1024);
    OUT(DMA_TX_BASE, 128);
    OUT(MAC_CONFIG, 12);
    OUT(DMA_CONTROL, 0x2002);
    OUT(DMA_MASK, 0x10041);
    OUT(DMA_TX_KICK, 1);
    assert(interrupt && IN(DMA_TX_DESC) == 128 && !(le32toh(tx[0]) >> 31));
    assert(s.link->tx == 1 && !memcmp(ram + 1024, p.bytes, p.size));
    SX7Packet sent;
    assert(sx7_dequeue(&s.link->to_host, &sent));
    const uint8_t *ip = sent.bytes + 14;
    assert(be16(ip + 10) && be16(ip + 26));
    uint8_t check[2];
    sx7_lan_check(check, sx7_lan_sum(ip, 20));
    assert(be16(check) == 0);
    sx7_lan_check(check, sx7_lan_sum(ip + 20, 11) + sx7_lan_sum(ip + 12, 8) + 17 + 11);
    assert(be16(check) == 0);
    OUT(DMA_STATUS, 0x10001);
    assert(!interrupt && sx7_enqueue(&s.link->to_device, sent.bytes, sent.size));
    OUT(DMA_RX_BASE, 256);
    sx7_lan_tick(&s);
    assert(!s.link->rx);
    rx[0] = htole32(0x80000000u);
    rx[1] = htole32(0x8000 | 1500);
    rx[2] = htole32(2048);
    sx7_lan_tick(&s);
    assert(s.link->rx == 1 && interrupt && IN(DMA_RX_DESC) == 256);
    assert(le32toh(rx[0]) == ((sent.size + 4u) << 16 | 0x320));
    assert(!memcmp(sent.bytes, ram + 2048, sent.size));
    tx[2] = htole32(LAN_BASE);
    tx[0] = htole32(0xf0200000u);
    OUT(DMA_TX_KICK, 1);
    assert(s.link->invalid == 1 && s.link->tx == 1);
    OUT(DMA_BUS, 1);
    assert(!interrupt && !IN(DMA_RX_DESC) && !IN(DMA_TX_DESC));
#undef OUT
#undef IN
}

/* Exercise both halves of a descriptor ring over several queue wraps.
 * One frame per descriptor, no sockets or external packet handling. */
static void ethernet_rings(void)
{
    enum { COUNT = 64, TX = 256, RX = 4096, SOURCE = 8192, DEST = 16384 };
    uint32_t memory[6144] = {0};
    uint8_t *ram = (uint8_t *)memory;
    SX7GMAC s = {0};
    qemu_irq irqs[32] = {[61 - 32] = 61};
    memset(&link_state, 0, sizeof(link_state));
    sx7_lan_init(&s, ram, irqs);
    s.link->active = 1;
#define PUT(reg, val) sx7_lan_access(&s, LAN_BASE + reg, val, true)
    PUT(DMA_TX_BASE, TX);
    PUT(DMA_RX_BASE, RX);
    PUT(MAC_CONFIG, 12);
    PUT(DMA_CONTROL, 0x2002);
    for (unsigned pass = 0; pass < 5; pass++) {
        for (unsigned i = 0; i < COUNT; i++) {
            uint32_t *tx = memory + TX / 4 + i * 8;
            uint32_t *rx = memory + RX / 4 + i * 8;
            assert(!(le32toh(tx[0]) >> 31) && !(le32toh(rx[0]) >> 31));
            tx[0] = htole32(0xf0000000u | (i + 1 == COUNT ? 0x200000 : 0));
            tx[1] = htole32(60);
            tx[2] = htole32(SOURCE + i * 64);
            memset(ram + SOURCE + i * 64, pass * COUNT + i, 60);
            rx[0] = htole32(0x80000000u);
            rx[1] = htole32(64 | (i + 1 == COUNT ? 0x8000 : 0));
            rx[2] = htole32(DEST + i * 64);
        }
        PUT(DMA_MASK, 0x10040); /* summary and RX, but no TX */
        PUT(DMA_TX_KICK, 1);
        assert(!interrupt && LAN_REG(&s, DMA_TX_DESC) == TX + 32 * 32);
        sx7_lan_tick(&s);
        assert(!interrupt && LAN_REG(&s, DMA_TX_DESC) == TX);
        PUT(DMA_MASK, 0x10041);
        assert(interrupt && LAN_REG(&s, DMA_STATUS) == 0x10001);
        PUT(DMA_STATUS, 0x10001);
        assert(!interrupt);
        for (unsigned i = 0; i < COUNT; i++) {
            SX7Packet frame;
            assert(sx7_dequeue(&s.link->to_host, &frame) && frame.size == 60);
            assert(!memcmp(frame.bytes, ram + SOURCE + i * 64, 60));
            assert(sx7_enqueue(&s.link->to_device, frame.bytes, frame.size));
        }
        PUT(DMA_MASK, 0x10001); /* summary and TX, but no RX */
        PUT(DMA_RX_KICK, 1);
        assert(!interrupt && LAN_REG(&s, DMA_RX_DESC) == RX + 32 * 32);
        sx7_lan_tick(&s);
        assert(!interrupt && LAN_REG(&s, DMA_RX_DESC) == RX);
        PUT(DMA_MASK, 0x41);    /* individual sources without summary */
        assert(!interrupt);
        PUT(DMA_MASK, 0x10041);
        assert(interrupt && LAN_REG(&s, DMA_STATUS) == 0x10040);
        PUT(DMA_STATUS, 0x10040);
        assert(!interrupt);
        for (unsigned i = 0; i < COUNT; i++) {
            assert(!memcmp(ram + SOURCE + i * 64, ram + DEST + i * 64, 60));
            assert(le32toh(memory[RX / 4 + i * 8]) == 0x400320);
        }
    }
    assert(s.link->tx == 320 && s.link->rx == 320 && !s.link->invalid && !s.link->missed);
    assert(s.link->irq_count == 10);
#undef PUT
}

static void radio(void)
{
    memset(&link_state, 0, sizeof(link_state));
    SX7Wifi w = {.link = &link_state};
    uint8_t command[128] = {0};
    stl_le_p(command, 263);
    stl_le_p(command + 8, 0x31410002);
    memcpy(command + 16, "escan", 6);
    stw_le_p(command + 26, 1);
    stw_le_p(command + 28, 7);
    sx7_wifi_command(&w, command, 30);
    assert(w.reply_size == 16 && ldl_le_p(w.reply + 8) == 0x31410002);
    assert(w.count == 1 && be32(w.events[0].bytes + 32) == 0);
    w.count = 0;
    link_state.active = 1;
    sx7_wifi_command(&w, command, 30);
    assert(w.count == 2 && link_state.scans == 2);
    uint8_t *event = w.events[0].bytes;
    assert(be16(event + 12) == 0x886c && be32(event + 28) == 69 && be32(event + 32) == 8);
    assert(lduw_le_p(event + 80) == 7 && ldl_le_p(event + 84) == 109);
    assert(!memcmp(event + 84 + 19, wifi_ssid, sizeof(wifi_ssid) - 1));
    w.count = 0;
    assert(!sx7_wifi_set(&w, 2, NULL, 0));
    uint8_t ssid[36] = {0}, reply[8192] = {0};
    assert(!sx7_wifi_set(&w, 26, ssid, 36) && !w.associated && !w.joining);
    stl_le_p(ssid, sizeof(wifi_ssid) - 1);
    memcpy(ssid + 4, wifi_ssid, sizeof(wifi_ssid) - 1);
    assert(!sx7_wifi_set(&w, 26, ssid, 36) && !w.associated && w.joining);
    for (unsigned i = 0; i < 50; i++) {
        sx7_wifi_tick(&w);
    }
    assert(w.associated && link_state.associated);
    assert(!sx7_wifi_get(&w, 23, NULL, 0, reply));
    assert(!memcmp(reply, wifi_bssid, 6));
    SX7Packet sent = sample(), received;
    assert(sx7_enqueue(&link_state.to_device, sent.bytes, sent.size));
    assert(sx7_wifi_receive(&w, &received) && received.size == sent.size);
    assert(!memcmp(received.bytes, sent.bytes, sent.size));
    assert(sx7_enqueue(&link_state.to_device, sent.bytes, sent.size));
    assert(!sx7_wifi_set(&w, 52, NULL, 0));
    assert(!w.associated && link_state.to_device.head == link_state.to_device.tail);
    assert(!sx7_wifi_set(&w, 26, ssid, sizeof(ssid)) && w.joining);
    assert(sx7_enqueue(&link_state.to_device, sent.bytes, sent.size));
    for (unsigned i = 0; i < 45; i++) {
        sx7_wifi_tick(&w);
    }
    assert(w.associated && !sx7_wifi_receive(&w, &received));
    assert(sx7_enqueue(&link_state.to_device, sent.bytes, sent.size));
    link_state.active = 0;
    assert(!sx7_wifi_receive(&w, &received)); /* carrier dropped before the tick */
    sx7_wifi_tick(&w);
    assert(link_state.to_device.head == link_state.to_device.tail);
    assert(!w.associated && !link_state.associated);
    assert(sx7_wifi_get(&w, 23, NULL, 0, reply) < 0);
    assert(sx7_wifi_set(&w, 263, (uint8_t *)"bad", 3) < 0);
    for (unsigned i = 0; i < 12; i++) {
        sx7_wifi_event(&w, 16, 0, 0);
    }
    assert(w.count == SX7_WIFI_EVENTS && link_state.missed);
}

static uint8_t event[257];

static unsigned hci(SX7Bluetooth *bt, uint16_t op, unsigned length, const void *args, unsigned status)
{
    uint8_t request[258] = {0};
    stw_le_p(request, op);
    request[2] = length;
    if (length) {
        memcpy(request + 3, args, length);
    }
    SX7BluetoothStatus *stats = &link_state.bluetooth;
    unsigned before = stats->events, errors = stats->errors;
    assert(sx7_bt_command(bt, stats, request, length + 3));
    assert(!sx7_bt_read(bt, stats, event, 0));
    unsigned size = 0;
    while (bt->size) {
        assert(stats->events == before && size <= sizeof(event) - 1);
        unsigned n = sx7_bt_read(bt, stats, event + size, MIN(16, sizeof(event) - size));
        assert(n && n <= 16);
        size += n;
    }
    if (sx7_peer_opcode(op)) {
        assert(stats->events == before + 1 && size == 6 && event[0] == 0x0f);
        assert(event[1] == 4 && event[2] == status && event[3] == 1 && lduw_le_p(event + 4) == op);
        assert(stats->errors == errors + (status != 0));
        return size;
    }
    assert(!sx7_bt_read(bt, stats, event, sizeof(event)) && stats->events == before + 1);
    assert(size >= 6 && event[0] == 0x0e && event[1] + 2u == size && event[2] == 1);
    assert(lduw_le_p(event + 3) == op && event[5] == status);
    assert(stats->errors == errors + (status != 0));
    return size;
}

static void bluetooth(void)
{
    SX7Bluetooth bt;
    SX7BluetoothStatus *stats = &link_state.bluetooth;
    sx7_bt_reset(&bt, stats);
    uint8_t request[4] = { 3, 12, 0 };
    assert(!sx7_bt_command(&bt, stats, request, 2));
    assert(!sx7_bt_command(&bt, stats, request, 4));
    assert(sx7_bt_command(&bt, stats, request, 3));
    assert(sx7_bt_read(&bt, stats, event, 3) == 3);
    assert(!sx7_bt_command(&bt, stats, request, 3)); /* credit outstanding */
    assert(sx7_bt_read(&bt, stats, event + 3, 16) == 3);
    assert(!memcmp(event, "\x0e\x04\x01\x03\x0c\x00", 6));
    assert(stats->requests[0] == 0x0c03 && !stats->requests[1]);
    assert(hci(&bt, 0x1001, 0, NULL, 0) == 14 && event[6] == 7 && event[10] == 15);
    assert(hci(&bt, 0x1002, 0, NULL, 0) == 70);
    assert(sx7_bt_supported(sx7_bt_lookup(0x1002)));
    assert(!sx7_bt_supported(sx7_bt_lookup(0x202d)));
    assert(!sx7_bt_supported(sx7_bt_lookup(0x202e)));
    assert(hci(&bt, 0x202d, 1, "\1", BT_UNKNOWN_COMMAND) == 6);
    assert(hci(&bt, 0x202e, 2, "\x84\3", BT_UNKNOWN_COMMAND) == 6);
    /* Command availability takes precedence over parameter validation. */
    assert(hci(&bt, 0x202e, 0, NULL, BT_UNKNOWN_COMMAND) == 6);
    uint8_t name[248] = { "Virtual radio" };
    assert(hci(&bt, 0x0c13, sizeof(name), name, 0) == 6);
    assert(hci(&bt, 0x0c14, 0, NULL, 0) == 254 && !memcmp(event + 6, name, 248));
    assert(hci(&bt, 0x1009, 0, NULL, 0) == 12 && memcmp(event + 6, wifi_address, 6));
    assert(hci(&bt, 0x0c6d, 2, "\1\0", 0) == 6);
    assert(hci(&bt, 0x1004, 1, "\1", 0) == 16 && event[8] == 2);
    assert(hci(&bt, 0x0c19, 0, NULL, 0) == 7 && !event[6]);
    hci(&bt, 0x0c1a, 1, "\x04", BT_BAD_PARAMETER);
    assert(!stats->state && !stats->history);
    hci(&bt, 0x0c1a, 1, "\x03", 0);
    assert(hci(&bt, 0x0c19, 0, NULL, 0) == 7 && event[6] == 3);
    assert(stats->state == (BT_INQUIRY_SCAN | BT_PAGE_SCAN));
    hci(&bt, 0x0c1a, 1, "\x00", 0);
    assert(!stats->state && stats->history == (BT_INQUIRY_SCAN | BT_PAGE_SCAN));
    hci(&bt, 0xfc01, 0, NULL, BT_UNKNOWN_COMMAND);
    hci(&bt, 0x1003, 1, "\x44", BT_BAD_PARAMETER);

    uint8_t scan[7] = { 0, 8, 0, 9, 0, 0, 0 };
    hci(&bt, 0x200b, 7, scan, BT_BAD_PARAMETER);
    scan[3] = 6;
    hci(&bt, 0x200b, 7, scan, 0);
    hci(&bt, 0x200c, 2, "\1\1", 0);
    assert(stats->state == BT_SCANNING && bt.duplicates);
    assert(stats->scan_starts == 1 && stats->scan_interval == 8 && stats->scan_window == 6);
    assert(!stats->active_scan && stats->filter_duplicates);
    assert((stats->history & BT_REPORTS_MASKED) && !(stats->history & BT_REPORTS_ENABLED));
    hci(&bt, 0x2001, 8, (uint8_t[8]){0}, 0);
    hci(&bt, 0x0c01, 8, (uint8_t[8]){[7] = 0x20}, 0);
    assert(!sx7_bt_reports_enabled(&bt));
    hci(&bt, 0x2001, 8, (uint8_t[8]){2}, 0);
    assert(sx7_bt_reports_enabled(&bt) && (stats->history & BT_REPORTS_ENABLED));
    hci(&bt, 0x200c, 2, "\1\0", 0);
    assert(!bt.duplicates && stats->scan_starts == 1);
    hci(&bt, 0x200b, 7, scan, BT_DISALLOWED);
    hci(&bt, 0x200a, 1, "\1", BT_DISALLOWED);
    assert((stats->history & BT_ADVERTISE_REQUEST) && !(stats->history & BT_ADVERTISING));
    hci(&bt, 0x200c, 2, "\0\0", 0);
    assert(!stats->state && (stats->history & BT_SCANNING) && (stats->history & BT_SCAN_REQUEST));
    uint8_t ad[32] = { 32 };
    hci(&bt, 0x2008, 32, ad, BT_BAD_PARAMETER);
    ad[0] = 3; ad[1] = 2; ad[2] = 1; ad[3] = 6;
    hci(&bt, 0x2008, 32, ad, 0);
    assert(!memcmp(ad, bt.adv, 32));
    uint8_t params[15] = { 0xa0, 0, 0xd0, 0, 1, 1, [13] = 7 };
    hci(&bt, 0x2006, 15, params, BT_UNSUPPORTED);
    params[4] = 3;
    hci(&bt, 0x2006, 15, params, 0);
    hci(&bt, 0x200a, 1, "\1", BT_BAD_PARAMETER);
    hci(&bt, 0x2005, 6, "\1\2\3\4\5\xc6", 0);
    hci(&bt, 0x200a, 1, "\1", 0);
    assert(stats->state == BT_ADVERTISING);
    hci(&bt, 0x200c, 2, "\1\0", BT_DISALLOWED);
    hci(&bt, 0x2006, 15, params, BT_DISALLOWED);
    hci(&bt, 0x0c03, 0, NULL, 0);
    assert(!stats->state && stats->commands == stats->events && !bt.adv[0] && !bt.random_set);
    assert(!bt.le_host && !bt.scan_enable && !strcmp((char *)bt.name, "SX7A Lab"));
    assert(stats->scan_starts == 1 && stats->scan_window == 6);
    assert((stats->history & BT_ADVERTISING) && (stats->history & BT_SCANNING));
    hci(&bt, 0x0401, 5, "\x33\x8b\x9e\x08\0", BT_UNKNOWN_COMMAND);
    hci(&bt, 0x200d, 25, (uint8_t[25]){0}, BT_DISALLOWED);
    assert((stats->history & BT_INQUIRY_REQUEST) && (stats->history & BT_CONNECT_REQUEST));
    assert(!stats->state);
    uint32_t history = stats->history;
    sx7_bt_reset(&bt, stats);
    assert(stats->history == history && !stats->state);
    assert(stats->requests[0] == 0x0c03 && stats->requests[1] == 0x1001);
    unsigned failed = 0, reset = 0;
    for (unsigned i = 0; i < 64; i++) {
        failed += stats->requests[i] == (0x200d | 25u << 16 | BT_DISALLOWED << 24);
        reset += stats->requests[i] == 0x0c03;
    }
    assert(failed == 1 && reset == 1);
    assert(link_state.scans == 2 && !link_state.associated); /* independent of Wi-Fi */
}

/* Perform just the seven passive reads on an associated combo module.
 * Each read must leave WLAN traffic working, even the 70-byte event
 * that needs five interrupt packets. No reset belongs to this sequence. */
static void radio_questions(void)
{
    assert(offsetof(SX7Net, resets) == 28);
    assert(sx7_bt_usb_request(0x2000, 0, 0));
    assert(sx7_bt_usb_request(0x2100, 0, 0));
    assert(!sx7_bt_usb_request(0x2001, 0, 0));
    assert(!sx7_bt_usb_request(0x2000, 1, 0));
    assert(!sx7_bt_usb_request(0x2000, 0, 2));
    assert(!sx7_bt_usb_request(0x2100, 0, 1));
    assert(!sx7_bt_usb_request(0x2100, 0, 2));

    memset(&link_state, 0, sizeof(link_state));
    SX7Wifi w = {.link = &link_state};
    SX7Bluetooth bt;
    SX7BluetoothStatus *s = &link_state.bluetooth;
    link_state.active = 1;
    sx7_radio_reset(&w, &bt); /* USB enumeration */
    assert(link_state.resets == 1);
    s->configured = 1;
    uint8_t ssid[36] = {0};
    stl_le_p(ssid, sizeof(wifi_ssid) - 1);
    memcpy(ssid + 4, wifi_ssid, sizeof(wifi_ssid) - 1);
    assert(!sx7_wifi_set(&w, 2, NULL, 0));
    assert(!sx7_wifi_set(&w, 26, ssid, sizeof(ssid)));
    for (unsigned i = 0; i < 45; i++) {
        sx7_wifi_tick(&w);
    }
    assert(w.associated && w.count == 2);
    SX7Packet sent = sample(), received;
    static const uint16_t reads[] = {0x1001, 0x1002, 0x1003, 0x1005, 0x2002, 0x2003, 0x201c};
    static const unsigned sizes[] = {14, 70, 14, 13, 9, 14, 14};
    /* Raw return parameters after the success byte. Unused tail bytes
     * in the measured supported-command bitmap are all zero. */
    static const uint8_t measured[7][64] = {
        "\x07\x54\x00\x07\x0f\x00\x04\x23",
        "\xff\xff\xff\x03\xcc\xff\xef\xff\xff\xff\xec\x1f\xf2\x0f\xe8\xfe"
        "\x3f\xf7\x8f\xff\x1c\x00\x04\x00\x61\xf7\xff\xff\x7f\xf8\xff\xff\xff\x3f",
        "\xbf\xfe\xcf\xfe\xdb\xff\x7b\x87",
        "\xfd\x03\x40\x08\x00\x01\x00",
        "\x1b\x00\x0f",
        "\x1f\x00\x00\x00\x00\x00\x00\x00",
        "\xff\xff\xff\xff\xff\x03\x00\x00",
    };
    for (unsigned i = 0; i < 7; i++) {
        assert(sx7_enqueue(&link_state.to_device, sent.bytes, sent.size));
        assert(hci(&bt, reads[i], 0, NULL, 0) == sizes[i]);
        assert(!memcmp(event + 6, measured[i], sizes[i] - 6));
        assert(s->requests[i] == reads[i] && s->configured == 1);
        assert(!s->errors && !s->state && !s->history);
        assert(w.up && w.associated && link_state.associated && link_state.resets == 1);
        assert(sx7_wifi_receive(&w, &received) && received.size == sent.size);
        assert(!memcmp(received.bytes, sent.bytes, sent.size));
    }
    assert(s->commands == 7 && s->events == 7 && !s->requests[7]);

    /* HCI Reset is local to Bluetooth. A USB reset also discards the
     * in-flight WLAN reply, input queue and unfinished HCI event. */
    sx7_wifi_command(&w, (uint8_t[16]){0}, 16);
    assert(sx7_enqueue(&link_state.to_device, sent.bytes, sent.size));
    hci(&bt, 0x0c03, 0, NULL, 0);
    assert(w.associated && w.count == 2 && w.reply_size == 16 && link_state.resets == 1);
    assert(sx7_bt_command(&bt, s, (uint8_t[]){2, 16, 0}, 3));
    assert(sx7_bt_read(&bt, s, event, 16) == 16);
    sx7_radio_reset(&w, &bt);
    assert(link_state.resets == 2 && link_state.active && !link_state.associated);
    assert(!w.up && !w.associated && !w.joining && !w.count && !w.reply_size);
    assert(!sx7_dequeue(&link_state.to_device, &received));
    assert(!s->configured && !sx7_bt_read(&bt, s, event, sizeof(event)));
    assert(s->commands == 9 && s->events == 8 && s->requests[7] == 0x0c03);
}

static void controller_setup(void)
{
    SX7Bluetooth bt;
    SX7BluetoothStatus *stats = &link_state.bluetooth;
    memset(stats, 0, sizeof(*stats));
    sx7_bt_reset(&bt, stats);
    assert(!sx7_bt_reports_enabled(&bt));
    assert(hci(&bt, 0x1003, 0, NULL, 0) == 14 && event[6] == 0xbf && event[12] == 0x7b);
    assert(hci(&bt, 0x0c55, 0, NULL, 0) == 7 && !event[6]);
    hci(&bt, 0x0c56, 1, (uint8_t[]){2}, BT_BAD_PARAMETER);
    hci(&bt, 0x0c56, 1, (uint8_t[]){1}, 0);
    assert(hci(&bt, 0x0c55, 0, NULL, 0) == 7 && event[6] == 1);
    assert(hci(&bt, 0x1004, 1, (uint8_t[]){1}, 0) == 16 && event[8] == 1);
    hci(&bt, 0x0c6d, 2, (uint8_t[]){1, 0}, 0);
    assert(hci(&bt, 0x1004, 1, (uint8_t[]){1}, 0) == 16 && event[8] == 3);
    assert(hci(&bt, 0x0c17, 0, NULL, 0) == 8 && lduw_le_p(event + 6) == 0x2000);
    hci(&bt, 0x0c18, 2, "\x56\x34", 0);
    hci(&bt, 0x0c18, 2, "\0\0", BT_BAD_PARAMETER);
    assert(hci(&bt, 0x0c17, 0, NULL, 0) == 8 && lduw_le_p(event + 6) == 0x3456);
    for (unsigned op = 0x0c1b; op <= 0x0c1d; op += 2) {
        assert(hci(&bt, op, 0, NULL, 0) == 10);
        assert(lduw_le_p(event + 6) == (op == 0x0c1b ? 0x0800 : 0x1000));
        assert(lduw_le_p(event + 8) == 0x12);
        const uint8_t activity[] = { 0x12, 0, 0x11, 0 };
        hci(&bt, op + 1, 4, activity, 0);
        hci(&bt, op + 1, 4, "\x13\0\x11\0", BT_BAD_PARAMETER);
        hci(&bt, op + 1, 4, "\x02\x10\x11\0", BT_BAD_PARAMETER);
        hci(&bt, op + 1, 4, "\x12\0\x10\0", BT_BAD_PARAMETER);
        hci(&bt, op + 1, 4, "\x12\0\x13\0", BT_BAD_PARAMETER);
        assert(hci(&bt, op, 0, NULL, 0) == 10 && !memcmp(event + 6, activity, 4));
    }
    for (uint16_t op = 0x0c42; op <= 0x0c46; op += 4) {
        assert(hci(&bt, op, 0, NULL, 0) == 7 && !event[6]);
        hci(&bt, op + 1, 1, "\1", 0);
        hci(&bt, op + 1, 1, "\2", BT_BAD_PARAMETER);
        assert(hci(&bt, op, 0, NULL, 0) == 7 && event[6] == 1);
    }
    hci(&bt, 0x0c43, 1, "\0", 0);
    assert(hci(&bt, 0x0c42, 0, NULL, 0) == 7 && !event[6]);
    assert(hci(&bt, 0x0c46, 0, NULL, 0) == 7 && event[6] == 1);
    assert(!stats->state);
    hci(&bt, 0x080f, 2, "\5\0", 0);
    hci(&bt, 0x080f, 2, "\0\1", BT_BAD_PARAMETER);
    assert(hci(&bt, 0x080e, 0, NULL, 0) == 8 && lduw_le_p(event + 6) == 5);
    hci(&bt, 0x0c24, 3, "\0\1\2", 0);
    assert(hci(&bt, 0x0c23, 0, NULL, 0) == 9 && !memcmp(event + 6, "\0\1\2", 3));
    hci(&bt, 0x0c33, 7, "\0\2\0\1\0\0\0", 0);
    assert(lduw_le_p(bt.host_buffer) == 512 && lduw_le_p(bt.host_buffer + 3) == 1);
    assert(hci(&bt, 0x0c58, 0, NULL, 0) == 7 && !event[6]);
    hci(&bt, 0x0c59, 1, "\xba", 0);
    hci(&bt, 0x0c59, 1, "\xb9", BT_BAD_PARAMETER);
    hci(&bt, 0x0c59, 1, "\x15", BT_BAD_PARAMETER);
    assert(bt.inquiry_power == -70);
    assert(hci(&bt, 0x2007, 0, NULL, 0) == 7 && !event[6]);
    assert(hci(&bt, 0x2018, 0, NULL, 0) == 14 && event[6] == 0xa7 && event[13] == 0xa7);
    fail_entropy = true;
    hci(&bt, 0x2018, 0, NULL, BT_HARDWARE_FAILURE);
    assert(!memcmp(event + 6, (uint8_t[8]){0}, 8));
    fail_entropy = false;
    assert(!stats->state && !stats->history);

    assert(hci(&bt, 0x200f, 0, NULL, 0) == 7 && event[6] == BT_LIST_CAPACITY);
    uint8_t entry[7] = {0};
    for (unsigned i = 0; i < BT_LIST_CAPACITY; i++) {
        entry[1] = i;
        hci(&bt, 0x2011, 7, entry, 0);
        hci(&bt, 0x2011, 7, entry, 0);
        assert(bt.entries == i + 1);
    }
    entry[0] = 1;
    hci(&bt, 0x2011, 7, entry, BT_NO_MEMORY);
    hci(&bt, 0x2012, 7, entry, BT_BAD_PARAMETER);
    hci(&bt, 0x2012, 7, (uint8_t[7]){0}, 0);
    assert(bt.entries == BT_LIST_CAPACITY - 1 && bt.accept[0][1] == BT_LIST_CAPACITY - 1);
    hci(&bt, 0x2011, 7, entry, 0);
    hci(&bt, 0x200b, 7, "\0\10\0\4\0\0\1", 0);
    hci(&bt, 0x200c, 2, "\1\1", 0);
    hci(&bt, 0x2010, 0, NULL, BT_DISALLOWED);
    hci(&bt, 0x2012, 7, entry, BT_DISALLOWED);
    hci(&bt, 0x200c, 2, "\0\0", 0);
    hci(&bt, 0x2010, 0, NULL, 0);
    assert(!bt.entries);
    hci(&bt, 0x2011, 7, entry, 0);
    hci(&bt, 0x0c03, 0, NULL, 0);
    assert(!bt.entries && !bt.link_policy && !bt.simple_pairing && bt.page_timeout == 0x2000);
    assert(!bt.device_class[1] && !bt.host_buffer[1] && !stats->state);
}

static void beacon(void)
{
    SX7Bluetooth bt;
    SX7BluetoothStatus *s = &link_state.bluetooth;
    *s = (SX7BluetoothStatus){ .configured = 1 };
    sx7_bt_reset(&bt, s);
    assert(!sx7_bt_beacon(&bt, s, 1000));
    s->beacon = 1;
    assert(!sx7_bt_beacon(&bt, s, 1000)); /* radio off */
    hci(&bt, 0x200b, 7, "\1\x14\0\7\0\0\0", 0);
    hci(&bt, 0x200c, 2, "\1\1", 0);
    assert(!sx7_bt_beacon(&bt, s, 300000)); /* default event mask */
    hci(&bt, 0x0c01, 8, (uint8_t[8]){[7] = 0x20}, 0);
    hci(&bt, 0x0c63, 8, (uint8_t[8]){[1] = 0x80}, 0);
    assert(bt.mask2[1] == 0x80 && sx7_bt_reports_enabled(&bt));
    bt.next_ad_us = 0;
    assert(!sx7_bt_beacon(&bt, s, 504375)); /* end of window is exclusive */
    bt.next_ad_us = 0;
    assert(sx7_bt_beacon(&bt, s, 604374));
    uint8_t report[45] = {0};
    assert(sx7_bt_read(&bt, s, report, 5) == 5);
    assert(report[0] == 0x3e && report[2] == 2 && report[3] == 1 && report[4] == 3);
    assert(!sx7_bt_beacon(&bt, s, 1000000) && !s->reports);
    /* Accept a second command, but don't interleave its event with this report. */
    assert(sx7_bt_command(&bt, s, (uint8_t[]){0x19,0x0c,0}, 3));
    unsigned more = sx7_bt_read(&bt, s, report + 5, sizeof(report) - 5);
    assert(more + 5 == report[1] + 2u && more + 5 == report[12] + 14u);
    assert(!memcmp(report + 5, sx7_beacon_id, 7) && report[13] == 2 && report[14] == 1);
    assert((int8_t)report[4 + more] == -56 && s->reports == 1);
    assert(sx7_bt_read(&bt, s, event, sizeof(event)) == 7 && event[0] == 0x0e);
    assert(s->events == s->commands + 1);
    assert(!sx7_bt_beacon(&bt, s, 1300000)); /* duplicates filtered */
    hci(&bt, 0x200c, 2, "\0\0", 0);
    hci(&bt, 0x200b, 7, "\0\x14\0\7\0\0\1", 0);
    hci(&bt, 0x200c, 2, "\1\0", 0);
    assert(!sx7_bt_beacon(&bt, s, 1700000)); /* empty accept list */
    hci(&bt, 0x200c, 2, "\0\0", 0);
    hci(&bt, 0x2011, 7, sx7_beacon_id, 0);
    hci(&bt, 0x200c, 2, "\1\0", 0);
    assert(sx7_bt_beacon(&bt, s, 2000000));
    unsigned size = sx7_bt_read(&bt, s, report, sizeof(report));
    assert(size == report[1] + 2u && size == 30);
    assert(s->reports == 2);
    assert(lduw_le_p(report + 18) == 0xffff && !lduw_le_p(report + 20));
    uint8_t expected[30];
    memcpy(expected, report, sizeof(expected));
    for (unsigned mode = 2; mode <= 3; ++mode) {
        s->beacon = mode;
        assert(sx7_bt_beacon(&bt, s, 1800000 + mode * 300000));
        assert(sx7_bt_read(&bt, s, report, sizeof(report)) == sizeof(expected));
        stw_le_p(expected + 18, 0x0058);
        stw_le_p(expected + 20, mode == 2 ? 0 : 0x11c1);
        assert(!memcmp(report, expected, sizeof(expected)));
    }
    s->beacon = BT_PHONE_LAST + 1;
    assert(!sx7_bt_beacon(&bt, s, 3000000));
    s->beacon = 0;
    assert(!sx7_bt_beacon(&bt, s, 3300000));
    hci(&bt, 0x0c03, 0, NULL, 0);
    assert(!bt.report_size && !bt.mask2[1] && s->reports == 4);
}

/* Model the standard discovery requests from the disposable guest.
 * The body of a write is synthetic and never used as setup data. */
static unsigned att_request(SX7Bluetooth *bt, const uint8_t *att, unsigned len, uint8_t *reply)
{
    SX7BluetoothStatus *s = &link_state.bluetooth;
    uint8_t out[8 + SX7_ATT_MTU] = {SX7_PEER_HANDLE, 0, 0, 0, 0, 0, 4, 0};
    assert(len && len <= SX7_ATT_MTU);
    out[2] = len + 4;
    out[4] = len;
    memcpy(out + 8, att, len);
    sx7_peer_out(&bt->peer, s, out, len + 8);
    assert(sx7_bt_read(bt, s, event, 16) == 7);
    assert(!memcmp(event, "\x13\5\1\x40\0\1\0", 7));
    uint8_t in[8 + SX7_ATT_MTU];
    unsigned n = sx7_peer_in(&bt->peer, in, 5);
    if (!n) {
        return 0;
    }
    n += sx7_peer_in(&bt->peer, in + n, sizeof(in) - n);
    assert(n > 8 && lduw_le_p(in) == 0x2040 && lduw_le_p(in + 2) == n - 4);
    assert(lduw_le_p(in + 4) == n - 8 && lduw_le_p(in + 6) == 4);
    memcpy(reply, in + 8, n - 8);
    return n - 8;
}

static void mobile_completions(SX7Bluetooth *bt)
{
    SX7BluetoothStatus *s = &link_state.bluetooth;
    uint8_t params[14] = {SX7_PEER_HANDLE, 0, 6, 0, 24, 0, 0, 0, 100};
    for (unsigned i = 0; i < SX7_PEER_EVENTS; ++i) {
        params[2] = 6 + i;
        hci(bt, 0x2013, sizeof(params), params, 0);
    }
    hci(bt, 0x2013, sizeof(params), params, BT_DISALLOWED);
    assert(bt->peer.pending == SX7_PEER_EVENTS);
    for (unsigned i = 0; i <= SX7_PEER_EVENTS; ++i) {
        assert(sx7_bt_read(bt, s, event, 4) == 4);
        assert(sx7_bt_read(bt, s, event + 4, 16) == 8);
        assert(event[0] == 0x3e && event[2] == 3 && lduw_le_p(event + 6) == 6 + i);
        if (!i) {
            params[2] = 6 + SX7_PEER_EVENTS;
            hci(bt, 0x2013, sizeof(params), params, 0);
        }
    }
    assert(!bt->peer.pending && !bt->peer.pos && !sx7_bt_read(bt, s, event, 32));
}

static void mobile_peer(void)
{
    SX7Bluetooth bt;
    SX7BluetoothStatus *s = &link_state.bluetooth;
    *s = (SX7BluetoothStatus){ .configured = 1 };
    sx7_bt_reset(&bt, s);
    uint8_t create[25] = { 16, 0, 8, 0, [13] = 12, [15] = 16, [19] = 100 };
    memcpy(create + 5, sx7_beacon_id, 7);
    assert(hci(&bt, 0x201c, 0, NULL, 0) == 14 && !memcmp(event + 6, "\xff\xff\xff\xff\xff\3\0\0", 8));
    hci(&bt, 0x200d, 25, create, BT_DISALLOWED);
    hci(&bt, 0x0c01, 8, (uint8_t[8]){0x10, [7] = 0x20}, 0);
    hci(&bt, 0x200b, 7, "\1\x14\0\7\0\0\0", 0);
    hci(&bt, 0x200c, 2, "\1\0", 0);
    for (unsigned mode = BT_PHONE_PRIMARY; mode <= BT_PHONE_LAST; mode++) {
        s->beacon = mode;
        bool extended = mode >= BT_PHONE_PROFILE;
        unsigned bytes = extended ? 13 : 11;
        uint64_t when = 1000000 * mode;
        assert(sx7_bt_beacon(&bt, s, when));
        assert(sx7_bt_read(&bt, s, event, 12) == 12);
        assert(!sx7_bt_beacon(&bt, s, when + 1));
        assert(sx7_bt_read(&bt, s, event + 12, 16) == bytes + 2);
        assert(!event[4] && event[1] == bytes + 12 && event[12] == bytes);
        assert(!memcmp(event + 5, sx7_beacon_id, 7));
        assert(event[13] == 2 && event[14] == 1 && event[15] == (mode >= BT_PHONE_LIMIT ? 1 : 6));
        assert(event[16] == bytes - 4 && !memcmp(event + 17, "\xff\x58\0\xc1\x11", 5));
        assert(event[22] == (mode == BT_PHONE_V80 ? 160 : 70) && event[23] == 0);
        assert(!extended || (event[24] == 4 && event[25] == 1));
        int expected = mode == BT_PHONE_WEAK ? -56 : mode == BT_PHONE_LIMIT || extended ? -47 :
                       mode == BT_PHONE_FAINT ? -48 : -24;
        assert((int8_t)event[13 + bytes] == expected);
        if (mode == BT_PHONE_PRIMARY) {
            assert(!sx7_bt_beacon(&bt, s, when + 2));
            continue;
        }
        assert(sx7_bt_beacon(&bt, s, when + 2));
        assert(sx7_bt_read(&bt, s, event, 16) == 14 && event[4] == 4);
        assert(!event[12] && (int8_t)event[13] == expected && !memcmp(event + 5, sx7_beacon_id, 7));
    }
    s->beacon = BT_PHONE_PROFILE;
    assert(sx7_bt_beacon(&bt, s, 12000000) && sx7_bt_read(&bt, s, event, 32) == 27);
    assert(sx7_bt_beacon(&bt, s, 12000001) && sx7_bt_read(&bt, s, event, 16) == 14);
    create[6] ^= 1;
    hci(&bt, 0x200d, 25, create, BT_UNSUPPORTED);
    create[6] ^= 1;
    create[13] = 17;
    hci(&bt, 0x200d, 25, create, BT_BAD_PARAMETER);
    create[13] = 12;
    hci(&bt, 0x200d, 25, create, 0);
    assert(bt.peer.linked && !bt.peer.wide && s->links == 1 && s->unmatched == 1 && !s->masked);
    assert(sx7_bt_read(&bt, s, event, 16) == 16);
    assert(sx7_bt_command(&bt, s, (uint8_t[]){0x19,0x0c,0}, 3));
    assert(sx7_bt_read(&bt, s, event + 16, 16) == 5);
    assert(!memcmp(event, "\x3e\x13\1\0\x40\0\0", 7) && !memcmp(event + 7, sx7_beacon_id, 7));
    assert(lduw_le_p(event + 14) == 12 && lduw_le_p(event + 18) == 100);
    assert(sx7_bt_read(&bt, s, event, 16) == 7 && event[0] == 0x0e);
    hci(&bt, 0x2016, 2, "\x40\0", 0);
    /* Command Status returned the command credit. Submit an update
     * while the remote features completion still awaits its USB read. */
    uint8_t new_params[14] = {SX7_PEER_HANDLE, 0, 12, 0, 16, 0, 0, 0, 100};
    hci(&bt, 0x2013, sizeof(new_params), new_params, 0);
    assert(sx7_bt_read(&bt, s, event, 16) == 14 && event[2] == 4);
    assert(sx7_bt_read(&bt, s, event, 16) == 12 && event[2] == 3);
    assert(lduw_le_p(event + 6) == 12 && lduw_le_p(event + 10) == 100);
    new_params[8] = 9;
    hci(&bt, 0x2013, sizeof(new_params), new_params, BT_BAD_PARAMETER);
    assert(!bt.peer.pending && bt.peer.linked);
    mobile_completions(&bt);
    uint8_t r[SX7_ATT_MTU];
    assert(att_request(&bt, (uint8_t[]){0x10,1,0,255,255,0,0x28}, 7, r) == 22);
    assert(r[0] == 0x11 && r[1] == 20 && !memcmp(r + 6, sx7_s0, 16));
    assert(att_request(&bt, (uint8_t[]){0x10,7,0,255,255,0,0x28}, 7, r) == 5 && r[4] == 10);
    assert(att_request(&bt, (uint8_t[]){8,1,0,6,0,2,0x28}, 7, r) == 5 && r[4] == 10);
    assert(att_request(&bt, (uint8_t[]){8,1,0,6,0,3,0x28}, 7, r) == 23);
    assert(r[4] == 0x1a && r[5] == LAB_C0 && !memcmp(r + 7, sx7_c0, 16));
    assert(att_request(&bt, (uint8_t[]){8,3,0,6,0,3,0x28}, 7, r) == 23);
    assert(r[4] == 0x0c && r[5] == LAB_C255 && r[19] == 255);
    assert(att_request(&bt, (uint8_t[]){8,6,0,6,0,3,0x28}, 7, r) == 5 && r[4] == 10);
    assert(att_request(&bt, (uint8_t[]){4,4,0,4,0}, 5, r) == 6 && lduw_le_p(r + 4) == 0x2902);
    assert(att_request(&bt, (uint8_t[12]){0x12,LAB_C255,0,123}, 12, r) == 5);
    assert(!memcmp(r, "\1\x12\6\0\3", 5));
    assert(s->att_count == 8 && s->last_access == 0x030c12 && s->boundary == 1);
    assert(s->service == 1 && s->declarations == 2 && s->descriptors == 1);
    assert(att_request(&bt, (uint8_t[9]){0x12,LAB_C255,0}, 9, r) == 5 && r[4] == 3);
    assert(s->last_access == 0x030912);
    assert(att_request(&bt, (uint8_t[]){0x0a,LAB_C0,0}, 3, r) == 5 && r[4] == 2);
    assert(att_request(&bt, (uint8_t[]){0x12,LAB_CCCD,0,1,0}, 5, r) == 5 && r[4] == 3);
    assert(!att_request(&bt, (uint8_t[]){0x52,LAB_C255,0}, 3, r));
    assert(att_request(&bt, (uint8_t[]){4,0}, 2, r) == 5 && r[4] == 4);
    assert(s->boundary == 5 && !s->ignored);
    sx7_peer_out(&bt.peer, s, (uint8_t[]){0x40,0,5,0,1,0,6,0,0}, 9);
    assert(s->ignored == 1 && !bt.peer.acl_size && sx7_bt_read(&bt, s, event, 16) == 7);
    hci(&bt, 0x0406, 3, "\x40\0\x13", 0);
    assert(sx7_bt_read(&bt, s, event, 16) == 6 && event[0] == 5 && event[5] == 0x16);
    assert(!bt.peer.linked && s->drops == 1);
    assert(!sx7_bt_beacon(&bt, s, 13000000)); /* single contact */
    hci(&bt, 0x200d, 25, create, BT_DISALLOWED);
    s->beacon = 0;
    assert(!sx7_bt_beacon(&bt, s, 13000001));
    s->beacon = BT_PHONE_NEAR;
    assert(sx7_bt_beacon(&bt, s, 13100000));
    assert(sx7_bt_read(&bt, s, event, 32) == 25);
    hci(&bt, 0x200c, 2, "\0\0", 0);
    assert(!sx7_bt_beacon(&bt, s, 13100002));
    hci(&bt, 0x0c03, 0, NULL, 0);
    assert(!bt.peer.used && !bt.peer.acl_size && !bt.peer.linked);
}

static void mobile_full_table(unsigned mode)
{
    SX7Bluetooth bt;
    SX7BluetoothStatus *s = &link_state.bluetooth;
    *s = (SX7BluetoothStatus){ .configured = 1, .beacon = mode };
    sx7_bt_reset(&bt, s);
    hci(&bt, 0x0c01, 8, (uint8_t[8]){0x10, [7] = 0x20}, 0);
    hci(&bt, 0x200c, 2, "\1\0", 0);
    assert(sx7_bt_beacon(&bt, s, 100000) && sx7_bt_read(&bt, s, event, 32) == 27);
    uint8_t create[25] = { 16, 0, 8, 0, [13] = 12, [15] = 16, [19] = 100 };
    memcpy(create + 5, sx7_beacon_id, 7);
    hci(&bt, 0x200d, 25, create, 0);
    assert(sx7_bt_read(&bt, s, event, 32) == 21 && bt.peer.linked && bt.peer.wide);
    /* A different selection cannot replace the database of an existing link. */
    s->beacon = BT_PHONE_PROFILE;
    assert(!sx7_bt_beacon(&bt, s, 200000));
    uint8_t r[SX7_ATT_MTU];
    assert(att_request(&bt, (uint8_t[]){16,1,0,255,255,0,40}, 7, r) == 22 && r[4] == 246);
    unsigned start = 1;
    for (unsigned i = 0; i < 82; i++) {
        unsigned decl = 2 + 3 * i;
        assert(att_request(&bt, (uint8_t[]){8,start,0,246,0,3,40}, 7, r) == 23);
        assert(r[0] == 9 && r[1] == 21 && r[2] == decl && r[5] == decl + 1);
        assert(r[4] == (i == 81 ? 0x0c : 0x1a) && r[19] == (i == 81 ? 255 : i));
        start = decl + 1;
    }
    assert(start == 246 && att_request(&bt, (uint8_t[]){8,246,0,246,0,3,40}, 7, r) == 5 && r[4] == 10);
    for (unsigned i = 0; i <= 80; i++) {
        unsigned h = 4 + 3 * i;
        assert(att_request(&bt, (uint8_t[]){4,h,0,h,0}, 5, r) == 6);
        assert(r[1] == 1 && r[2] == h && lduw_le_p(r + 4) == 0x2902);
    }
    assert(s->declarations == 82 && s->descriptors == 81);
    assert(att_request(&bt, (uint8_t[]){4,244,0,246,0}, 5, r) == 10);
    assert(r[1] == 1 && lduw_le_p(r + 4) == 0x2902 && lduw_le_p(r + 8) == 0x2803);
    assert(att_request(&bt, (uint8_t[]){4,246,0,255,255}, 5, r) == 20 && r[1] == 2 && r[16] == 255);
    assert(att_request(&bt, (uint8_t[]){4,247,0,255,255}, 5, r) == 5 && r[4] == 10);
    assert(att_request(&bt, (uint8_t[]){18,244,0,1,0}, 5, r) == 5 && r[4] == 3);
    assert(att_request(&bt, (uint8_t[22]){18,246,0}, 22, r) == 5);
    assert(r[4] == 3 && s->last_access == 0x031612 && s->boundary == 2);
    assert(!s->ignored && !s->masked && !s->unmatched);
}

static void mobile_scan_policy(void)
{
    SX7Bluetooth bt;
    SX7BluetoothStatus *s = &link_state.bluetooth;
    *s = (SX7BluetoothStatus){ .configured = 1, .beacon = BT_PHONE_LIMIT };
    sx7_bt_reset(&bt, s);
    hci(&bt, 0x0c01, 8, (uint8_t[8]){[7] = 0x20}, 0);
    hci(&bt, 0x200c, 2, "\1\1", 0);  /* Passive scan with duplicate suppression. */
    assert(sx7_bt_beacon(&bt, s, 100000));
    assert(sx7_bt_read(&bt, s, event, 32) == 25 && !event[4]);
    assert(!sx7_bt_beacon(&bt, s, 100001) && !bt.awaiting_reply);
    assert(!sx7_bt_beacon(&bt, s, 500000));
    hci(&bt, 0x200c, 2, "\0\0", 0);
    hci(&bt, 0x200b, 7, "\1\x10\0\x10\0\0\0", 0);
    hci(&bt, 0x200c, 2, "\1\1", 0);
    assert(sx7_bt_beacon(&bt, s, 800000));
    assert(sx7_bt_read(&bt, s, event, 32) == 25 && !event[4]);
    assert(sx7_bt_beacon(&bt, s, 800001));
    assert(sx7_bt_read(&bt, s, event, 16) == 14 && event[4] == 4);
    assert(!sx7_bt_beacon(&bt, s, 1200000));
    hci(&bt, 0x200c, 2, "\0\0", 0);
    hci(&bt, 0x200c, 2, "\1\0", 0);
    assert(sx7_bt_beacon(&bt, s, 1500000));
    assert(sx7_bt_read(&bt, s, event, 32) == 25);
    s->beacon = 0;  /* The old scan reply cannot follow a withdrawn primary. */
    assert(!sx7_bt_beacon(&bt, s, 1500001) && !bt.awaiting_reply && !bt.peer.offered);
    assert(s->reports == 4 && s->scan_starts == 3 && !s->links);
}

int main(void)
{
    queues();
    ethernet();
    ethernet_rings();
    radio();
    bluetooth();
    controller_setup();
    beacon();
    mobile_peer();
    mobile_full_table(BT_PHONE_WIDE);
    mobile_full_table(BT_PHONE_V80);
    mobile_scan_policy();
    radio_questions();
    return 0;
}
