/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controller side of the internal BCM43569's USB HCI. The optional test
 * beacon is local to this virtual adapter. There is no host radio access.
 *
 * Seven HCI read replies are from the M60-D1 measurement at 07:00 UTC.
 * The bitmap describes the chip. The emulator implements a subset of
 * those commands and uses a synthetic address. Buffer credits are not
 * a measurement of the number of simultaneous links. */
#ifndef SX7_BLUETOOTH_H
#define SX7_BLUETOOTH_H
#include "lumo-net.h"

enum {
    BT_UNKNOWN_COMMAND = 0x01, BT_NO_MEMORY = 0x07, BT_DISALLOWED = 0x0c,
    BT_UNSUPPORTED = 0x11, BT_BAD_PARAMETER = 0x12,
    BT_HARDWARE_FAILURE = 0x03,
    BT_ACL_BYTES = 1021, BT_ACL_COUNT = 8, BT_LE_BYTES = 27, BT_LE_COUNT = 15,
    /* Lab capacity. No measured entry count for this controller revision. */
    BT_LIST_CAPACITY = 8,
    BT_ADVERTISING = 1, BT_SCANNING = 2,
    BT_INQUIRY_SCAN = 4, BT_PAGE_SCAN = 8,
    BT_EVENT_POLL = 16, BT_ACL_TRAFFIC = 32, BT_VOICE_INTERFACE = 64,
    BT_INQUIRY_REQUEST = 128, BT_CONNECT_REQUEST = 256,
    BT_ADVERTISE_REQUEST = 512, BT_SCAN_REQUEST = 1024,
    BT_REPORTS_ENABLED = 2048, BT_REPORTS_MASKED = 4096, BT_PEER_LINK = 8192,
};

#include "lumo-peer.h"

typedef struct {
    SX7Peer peer;
    uint8_t event[257];  /* 2-byte event header and at most 255 parameters */
    unsigned sent, size;
    uint8_t mask[8], mask2[8], le_mask[8], name[248], scan_enable, le_host, simple_pairing;
    uint8_t page[4], inquiry[4], device_class[3], host_buffer[7];
    uint8_t page_scan_type, inquiry_scan_type;
    uint16_t page_timeout, link_policy;
    int8_t inquiry_power;
    uint8_t random[6], adv_params[15], adv[32], response[32], scan_params[7];
    uint8_t accept[BT_LIST_CAPACITY][7], entries;
    uint8_t report[45];
    unsigned report_offset, report_size;
    uint64_t scan_start_us, next_ad_us;
    bool beacon_seen, awaiting_reply;
    bool random_set, advertising, scanning, duplicates;
} SX7Bluetooth;

/* USB HCI class request, without an H4 packet type. The device form
 * (0x20) and the interface form (0x21) both select Bluetooth on index
 * zero. The WLAN firmware uses 0x21 on interface two. */
static inline bool sx7_bt_usb_request(int request, int value, int index)
{
    return (request == 0x2000 || request == 0x2100) && !value && !index;
}

static void sx7_bt_reset(SX7Bluetooth *bt, SX7BluetoothStatus *stats)
{
    *bt = (SX7Bluetooth){
        .name = "SX7A Lab",
        .mask = { 0xff, 0xff, 0xff, 0xff, 0xff, 0x1f },
        .le_mask = { 0x1f },
        .page_timeout = 0x2000,
        .page = { 0, 8, 0x12, 0 }, .inquiry = { 0, 16, 0x12, 0 },
        .adv_params = { 0, 8, 0, 8, [13] = 7 },
        .scan_params = { 0, 0x10, 0, 0x10, 0 },
    };
    stats->state = 0;
}

/* Bluetooth Core, Vol 4 Part E. Each entry gives the command
 * parameter count and its location in Read Local Supported Commands.
 * The latter command has no feature bit of its own. */
typedef struct {
    uint16_t opcode;
    uint8_t length, octet, bit;
} SX7BtCommand;

static const SX7BtCommand sx7_bt_commands[] = {
    { 0x0406, 3, 0, 5 }, { 0x200d, 25, 26, 4 },
    { 0x2013, 14, 27, 2 }, { 0x2016, 2, 27, 5 },
    { 0x080e, 0, 5, 3 }, { 0x080f, 2, 5, 4 },
    { 0x0c01, 8, 5, 6 }, { 0x0c03, 0, 5, 7 },
    { 0x0c13, 248, 7, 0 }, { 0x0c14, 0, 7, 1 },
    { 0x0c17, 0, 7, 4 }, { 0x0c18, 2, 7, 5 },
    { 0x0c19, 0, 7, 6 }, { 0x0c1a, 1, 7, 7 },
    { 0x0c1b, 0, 8, 0 }, { 0x0c1c, 4, 8, 1 },
    { 0x0c1d, 0, 8, 2 }, { 0x0c1e, 4, 8, 3 },
    { 0x0c23, 0, 9, 0 }, { 0x0c24, 3, 9, 1 },
    { 0x0c33, 7, 10, 6 },
    { 0x0c42, 0, 12, 4 }, { 0x0c43, 1, 12, 5 },
    { 0x0c46, 0, 13, 0 }, { 0x0c47, 1, 13, 1 },
    { 0x0c55, 0, 17, 5 }, { 0x0c56, 1, 17, 6 },
    { 0x0c58, 0, 18, 0 },
    { 0x0c59, 1, 18, 1 },
    { 0x0c63, 8, 22, 2 },
    { 0x0c6c, 0, 24, 5 }, { 0x0c6d, 2, 24, 6 },
    { 0x1001, 0, 14, 3 }, { 0x1002, 0, 0xff, 0 },
    { 0x1003, 0, 14, 5 }, { 0x1004, 1, 14, 6 },
    { 0x1005, 0, 14, 7 }, { 0x1009, 0, 15, 1 },
    { 0x2001, 8, 25, 0 }, { 0x2002, 0, 25, 1 }, { 0x2003, 0, 25, 2 },
    { 0x2005, 6, 25, 4 }, { 0x2006, 15, 25, 5 }, { 0x2007, 0, 25, 6 },
    { 0x2008, 32, 25, 7 }, { 0x2009, 32, 26, 0 },
    { 0x200a, 1, 26, 1 }, { 0x200b, 7, 26, 2 }, { 0x200c, 2, 26, 3 },
    { 0x200f, 0, 26, 6 }, { 0x2010, 0, 26, 7 },
    { 0x2011, 7, 27, 0 }, { 0x2012, 7, 27, 1 },
    { 0x2018, 0, 27, 7 }, { 0x201c, 0, 28, 3 },
    /* Known LE privacy commands, absent from the measured bitmap. */
    { 0x202d, 1, 35, 1 }, { 0x202e, 2, 35, 2 },
};

static const uint8_t sx7_bt_bitmap[64] = {
    0xff, 0xff, 0xff, 0x03, 0xcc, 0xff, 0xef, 0xff,
    0xff, 0xff, 0xec, 0x1f, 0xf2, 0x0f, 0xe8, 0xfe,
    0x3f, 0xf7, 0x8f, 0xff, 0x1c, 0x00, 0x04, 0x00,
    0x61, 0xf7, 0xff, 0xff, 0x7f, 0xf8, 0xff, 0xff,
    0xff, 0x3f,
};

static inline bool sx7_bt_supported(const SX7BtCommand *cmd)
{
    return cmd && (cmd->opcode == 0x1002 ||
                   (cmd->octet < sizeof(sx7_bt_bitmap) && cmd->bit < 8 &&
                    (sx7_bt_bitmap[cmd->octet] & (1u << cmd->bit))));
}

static const SX7BtCommand *sx7_bt_lookup(uint16_t opcode)
{
    for (unsigned i = 0; i < sizeof(sx7_bt_commands) / sizeof(*sx7_bt_commands); i++) {
        if (sx7_bt_commands[i].opcode == opcode) {
            return &sx7_bt_commands[i];
        }
    }
    return NULL;
}

/* Both BR/EDR scan activities use 0.625 ms slots. Setting their
 * intervals alone does not make the device visible or connectable. */
static unsigned sx7_bt_activity(uint8_t *activity, const uint8_t *p)
{
    unsigned interval = lduw_le_p(p), window = lduw_le_p(p + 2);
    if ((interval & 1) || interval < 0x12 || interval > 0x1000 ||
        window < 0x11 || window > interval) {
        return BT_BAD_PARAMETER;
    }
    memcpy(activity, p, 4);
    return 0;
}

static unsigned sx7_bt_filter(SX7Bluetooth *bt, uint16_t op, const uint8_t *p)
{
    if ((bt->scanning && bt->scan_params[6]) || (bt->advertising && bt->adv_params[14])) {
        return BT_DISALLOWED;
    }
    if (op == 0x2010) {
        memset(bt->accept, 0, sizeof(bt->accept));
        bt->entries = 0;
        return 0;
    }
    if (p[0] > 1) { /* public or random, legacy LE */
        return BT_BAD_PARAMETER;
    }
    for (unsigned i = 0; i < bt->entries; i++) {
        if (!memcmp(bt->accept[i], p, 7)) {
            if (op == 0x2012) {
                bt->entries--;
                if (i != bt->entries) {
                    memcpy(bt->accept[i], bt->accept[bt->entries], 7);
                }
                memset(bt->accept[bt->entries], 0, 7);
            }
            return 0;
        }
    }
    if (op == 0x2012) {
        return BT_BAD_PARAMETER;
    }
    if (bt->entries == BT_LIST_CAPACITY) {
        return BT_NO_MEMORY;
    }
    memcpy(bt->accept[bt->entries++], p, 7);
    return 0;
}

static unsigned sx7_bt_le(SX7Bluetooth *bt, uint16_t opcode, const uint8_t *p)
{
    switch (opcode) {
    case 0x2005: /* LE Set Random Address */
        if (bt->advertising || bt->scanning) {
            return BT_DISALLOWED;
        }
        memcpy(bt->random, p, 6);
        bt->random_set = true;
        break;
    case 0x2006: { /* Legacy advertising parameters */
        if (bt->advertising) {
            return BT_DISALLOWED;
        }
        if (p[4] > 4 || p[5] > 1 || p[6] > 1 || !p[13] || p[13] > 7 || p[14] > 3) {
            return BT_BAD_PARAMETER;
        }
        /* Directed modes need a peer and, for high duty cycle, a timeout. */
        if (p[4] == 1 || p[4] == 4) {
            return BT_UNSUPPORTED;
        }
        unsigned low = lduw_le_p(p), high = lduw_le_p(p + 2);
        if (low < (p[4] ? 0xa0u : 0x20u) || high > 0x4000 || low > high) {
            return BT_BAD_PARAMETER;
        }
        memcpy(bt->adv_params, p, 15);
        break;
    }
    case 0x2008: /* Advertising data */
    case 0x2009: /* Scan response data */
        if (p[0] > 31) {
            return BT_BAD_PARAMETER;
        }
        memcpy(opcode == 0x2008 ? bt->adv : bt->response, p, 32);
        break;
    case 0x200a:
        if (p[0] > 1 || (p[0] && bt->adv_params[5] && !bt->random_set)) {
            return BT_BAD_PARAMETER;
        }
        if (p[0] && (bt->scanning || bt->peer.linked)) {
            return BT_DISALLOWED;
        }
        bt->advertising = p[0];
        break;
    case 0x200b: {
        if (bt->scanning) {
            return BT_DISALLOWED;
        }
        unsigned interval = lduw_le_p(p + 1), window = lduw_le_p(p + 3);
        if (p[0] > 1 || window < 4 || window > interval || interval > 0x4000 ||
            p[5] > 1 || p[6] > 1) {
            return BT_BAD_PARAMETER;
        }
        memcpy(bt->scan_params, p, 7);
        break;
    }
    case 0x200c:
        if (p[0] > 1 || p[1] > 1 || (p[0] && bt->scan_params[5] && !bt->random_set)) {
            return BT_BAD_PARAMETER;
        }
        if (p[0] && bt->advertising) {
            return BT_DISALLOWED;
        }
        if (p[0] && !bt->scanning) {
            bt->beacon_seen = false;
        }
        if (!p[0]) {
            bt->awaiting_reply = false;
        }
        bt->scanning = p[0];
        bt->duplicates = p[1];
        break;
    case 0x2010:
    case 0x2011:
    case 0x2012:
        return sx7_bt_filter(bt, opcode, p);
    default:
        return BT_UNKNOWN_COMMAND;
    }
    return 0;
}

static bool sx7_bt_reports_enabled(const SX7Bluetooth *bt)
{
    /* Both masks gate a legacy advertising report (Core v4.1, Vol 4, E). */
    return (bt->mask[7] & 0x20) && (bt->le_mask[0] & 2);
}

/* The three nonconnectable beacons and the virtual phone tests
 * share a fixed lab address. No user-supplied advertising bytes.
 * A report must fit the scan window and both event masks. */
static const uint8_t sx7_beacon_id[] = { 1, 0x02, 0, 0x21, 7, 0x57, 0xc2 };

static bool sx7_bt_beacon(SX7Bluetooth *bt, SX7BluetoothStatus *stats, uint64_t now_us)
{
    static const uint8_t ad[] = {
        2, 1, 6, /* Flags */
        7, 0xff, 0xff, 0xff, 0, 0, 0x46, 0, /* Test company and product */
        4, 9, 'L', 'a', 'b',
    };
    unsigned mode = qatomic_load_acquire(&stats->beacon);
    SX7Peer *peer = &bt->peer;
    if (mode != peer->selection) {
        peer->selection = mode;
        peer->offered = peer->used = false;
        bt->awaiting_reply = false;
        bt->next_ad_us = 0;
    }
    if (!stats->configured || !mode || mode > BT_PHONE_LAST || peer->linked || peer->used) {
        bt->next_ad_us = 0;
        return false;
    }
    bool phone = mode >= BT_PHONE_PRIMARY;
    /* Limit and faint differ only in RSSI. Profile adds the scanner's
     * optional security field to the offline limit fixture. The peer
     * still refuses every value request and cannot complete pairing. */
    static const int8_t strength[] = {
        0, -56, -56, -56, [BT_PHONE_PRIMARY] = -24, [BT_PHONE_WEAK] = -56,
        [BT_PHONE_NEAR] = -24, [BT_PHONE_LIMIT] = -47, [BT_PHONE_FAINT] = -48,
        [BT_PHONE_PROFILE] = -47, [BT_PHONE_WIDE] = -47, [BT_PHONE_V80] = -47,
    };
    int8_t signal = strength[mode];
    if (bt->awaiting_reply && !bt->report_size) {
        bt->awaiting_reply = false;
        if (bt->scanning && bt->scan_params[0] && sx7_bt_reports_enabled(bt)) {
            /* Active scan delivers an empty SCAN_RSP after ADV_IND.
             * Do not overwrite a partly read primary or complete a
             * different scan cycle's transaction. */
            uint8_t *r = bt->report;
            r[0] = 0x3e;
            r[1] = 12;
            r[2] = 2;
            r[3] = 1;
            r[4] = 4;
            memcpy(r + 5, sx7_beacon_id, sizeof(sx7_beacon_id));
            r[12] = 0;
            r[13] = (uint8_t)signal;
            bt->report_size = 14;
            bt->report_offset = 0;
            return true;
        }
    }
    if (now_us < bt->next_ad_us) {
        return false;
    }
    /* A 100 ms interval plus fixed lab jitter. Model at most one event
     * per tick and skip missed slots after a pause on the host. */
    uint64_t when = bt->next_ad_us;
    if (!when || now_us - when > 100000) {
        when = now_us;
    }
    bt->next_ad_us = when + 100000 + ((when / 625 + 7) % 17) * 625;
    if (!bt->scanning || when < bt->scan_start_us || bt->report_size ||
        (bt->duplicates && bt->beacon_seen) || !sx7_bt_reports_enabled(bt)) {
        return false;
    }
    unsigned interval = lduw_le_p(bt->scan_params + 1) * 625;
    unsigned window = lduw_le_p(bt->scan_params + 3) * 625;
    if (!interval || (when - bt->scan_start_us) % interval >= window) {
        return false;
    }
    if (bt->scan_params[6]) {
        unsigned i = 0;
        while (i < bt->entries && memcmp(bt->accept[i], sx7_beacon_id, sizeof(sx7_beacon_id))) {
            i++;
        }
        if (i == bt->entries) {
            return false;
        }
    }
    /* Phone fixtures omit the Lab name. Keep the extended field inside
     * the manufacturer record. Never use a host adapter or host payload. */
    unsigned length = mode >= BT_PHONE_PROFILE ? 13 : phone ? 11 : sizeof(ad);
    uint8_t *r = bt->report;
    r[0] = 0x3e;
    r[1] = 12 + length;
    r[2] = 2;
    r[3] = 1;
    r[4] = phone ? 0 : 3; /* ADV_IND or ADV_NONCONN_IND */
    memcpy(r + 5, sx7_beacon_id, sizeof(sx7_beacon_id));
    r[12] = length;
    memcpy(r + 13, ad, phone ? 11 : sizeof(ad));
    if (mode >= 2) {
        stw_le_p(r + 13 + 5, 0x0058);
    }
    if (mode >= 3) {
        stw_le_p(r + 13 + 7, 0x11c1);
    }
    if (mode >= BT_PHONE_LIMIT) {
        r[15] = 0x01; /* LE limited discoverable */
    }
    if (mode >= BT_PHONE_PROFILE) {
        r[16] = 9;
        /* Legacy 70 has a direct encoding. The newer header packs the
         * version in seven bits and one target bit below it. */
        if (mode == BT_PHONE_V80) {
            r[22] = 80 << 1;
        }
        r[24] = 4;
        r[25] = 1;
    }
    r[13 + length] = (uint8_t)signal;
    bt->awaiting_reply = mode > BT_PHONE_PRIMARY && bt->scan_params[0];
    peer->offered = phone;
    bt->report_size = 14 + length;
    bt->report_offset = 0;
    bt->beacon_seen = true;
    return true;
}

/* A single outstanding command credit. USB supplies the packet type,
 * so there is no H4 prefix in either of the two directions. */
static bool sx7_bt_command(SX7Bluetooth *bt, SX7BluetoothStatus *stats,
                           const uint8_t *data, unsigned length)
{
    if (length < 3 || length != 3u + data[2] || bt->size) {
        stats->errors++;
        return false;
    }
    uint16_t opcode = lduw_le_p(data);
    const SX7BtCommand *cmd = sx7_bt_lookup(opcode);
    const uint8_t *p = data + 3;
    uint8_t *out = bt->event + 6;
    unsigned n = 0, status = 0;
    bool scanning = bt->scanning;
    static const uint8_t version[] = { 7, 0x54, 0, 7, 0x0f, 0, 4, 0x23 };
    static const uint8_t address[] = { 3, 5, 0x21, 7, 0x57, 2 };
    static const uint8_t features[] = { 0xbf, 0xfe, 0xcf, 0xfe, 0xdb, 0xff, 0x7b, 0x87 };
    stats->commands++;
    /* Keep requests separate from activity. Even an unsupported command
     * tells us the guest tried to discover or connect to a nearby device. */
    switch (opcode) {
    case 0x0401: /* Inquiry */
        stats->history |= BT_INQUIRY_REQUEST;
        break;
    case 0x0405: /* Create Connection */
    case 0x200d: /* LE Create Connection */
        stats->history |= BT_CONNECT_REQUEST;
        break;
    case 0x200a:
    case 0x200c:
        if (data[2] && *p == 1) {
            stats->history |= opcode == 0x200a ? BT_ADVERTISE_REQUEST : BT_SCAN_REQUEST;
        }
        break;
    }
    memset(bt->event, 0, sizeof(bt->event));
    if (!sx7_bt_supported(cmd)) {
        status = BT_UNKNOWN_COMMAND;
    } else if (cmd->length != data[2]) {
        status = BT_BAD_PARAMETER;
    } else {
        switch (opcode) {
        case 0x0406: case 0x200d: case 0x2013: case 0x2016:
            if (opcode == 0x200d && (bt->advertising || (p[12] && !bt->random_set))) {
                status = bt->advertising ? BT_DISALLOWED : BT_BAD_PARAMETER;
            } else {
                status = sx7_peer_command(&bt->peer, stats, sx7_beacon_id, bt->mask,
                                          bt->le_mask[0], opcode, p);
            }
            break;
        case 0x080e: n = 2; stw_le_p(out, bt->link_policy); break;
        case 0x080f: /* Preferences for subsequent BR/EDR links */
            if (lduw_le_p(p) & ~7u) {
                status = BT_BAD_PARAMETER;
            } else {
                bt->link_policy = lduw_le_p(p);
            }
            break;
        case 0x0c01: memcpy(bt->mask, p, 8); break;
        case 0x0c03: sx7_bt_reset(bt, stats); break;
        case 0x0c13: memcpy(bt->name, p, sizeof(bt->name)); break;
        case 0x0c14: n = sizeof(bt->name); memcpy(out, bt->name, n); break;
        case 0x0c17: n = 2; stw_le_p(out, bt->page_timeout); break;
        case 0x0c18:
            if (!lduw_le_p(p)) {
                status = BT_BAD_PARAMETER;
            } else {
                bt->page_timeout = lduw_le_p(p);
            }
            break;
        case 0x0c19: n = 1; out[0] = bt->scan_enable; break;
        case 0x0c1a:
            if (*p > 3) {
                status = BT_BAD_PARAMETER;
            } else {
                bt->scan_enable = *p;
            }
            break;
        case 0x0c1b: n = 4; memcpy(out, bt->page, n); break;
        case 0x0c1c: status = sx7_bt_activity(bt->page, p); break;
        case 0x0c1d: n = 4; memcpy(out, bt->inquiry, n); break;
        case 0x0c1e: status = sx7_bt_activity(bt->inquiry, p); break;
        case 0x0c23: n = 3; memcpy(out, bt->device_class, n); break;
        case 0x0c24: memcpy(bt->device_class, p, 3); break;
        case 0x0c33: memcpy(bt->host_buffer, p, 7); break;
        case 0x0c42: n = 1; out[0] = bt->inquiry_scan_type; break;
        case 0x0c46: n = 1; out[0] = bt->page_scan_type; break;
        case 0x0c43: /* Standard (0) or interlaced (1) inquiry/page scanning */
        case 0x0c47:
            if (*p > 1) {
                status = BT_BAD_PARAMETER;
            } else if (opcode == 0x0c43) {
                bt->inquiry_scan_type = *p;
            } else {
                bt->page_scan_type = *p;
            }
            break;
        case 0x0c55: n = 1; out[0] = bt->simple_pairing; break;
        case 0x0c56:
            if (*p != 1) {
                status = BT_BAD_PARAMETER;
            } else {
                bt->simple_pairing = 1;
            }
            break;
        case 0x0c58: /* Inquiry response power */
        case 0x2007: /* Advertising channel power */
            n = 1; /* 0 dBm nominal. No physical transmitter. */
            break;
        case 0x0c59: /* Inquiry transmit power is separate from response power. */
            if ((int8_t)*p < -70 || (int8_t)*p > 20) {
                status = BT_BAD_PARAMETER;
            } else {
                bt->inquiry_power = (int8_t)*p;
            }
            break;
        case 0x0c63: memcpy(bt->mask2, p, 8); break;
        case 0x0c6c: n = 2; out[0] = bt->le_host; break;
        case 0x0c6d:
            if (*p > 1 || p[1] > 1) {
                status = BT_BAD_PARAMETER;
            } else if (p[1]) {
                status = BT_UNSUPPORTED;
            } else {
                bt->le_host = *p;
            }
            break;
        case 0x1001: n = sizeof(version); memcpy(out, version, n); break;
        case 0x1002: n = sizeof(sx7_bt_bitmap); memcpy(out, sx7_bt_bitmap, n); break;
        case 0x1003: n = sizeof(features); memcpy(out, features, n); break;
        case 0x1004: /* Extended features, controller and host pages */
            n = 10;
            out[0] = p[0];
            out[1] = 1;
            if (!p[0]) {
                memcpy(out + 2, features, sizeof(features));
            } else if (p[0] == 1) {
                out[2] = (bt->le_host << 1) | bt->simple_pairing;
            }
            break;
        case 0x1005: /* BR/EDR ACL and synchronous packets */
            n = 7;
            stw_le_p(out, BT_ACL_BYTES);
            out[2] = 64;
            stw_le_p(out + 3, BT_ACL_COUNT);
            stw_le_p(out + 5, 1);
            break;
        case 0x1009: n = sizeof(address); memcpy(out, address, n); break;
        case 0x2001: memcpy(bt->le_mask, p, 8); break;
        case 0x2002: /* Dedicated LE packet pool */
            n = 3;
            stw_le_p(out, BT_LE_BYTES);
            out[2] = BT_LE_COUNT;
            break;
        case 0x2003: n = 8; out[0] = 0x1f; break;
        case 0x200f: n = 1; out[0] = BT_LIST_CAPACITY; break;
        case 0x2018: /* LE Rand. Only the guest receives these bytes. */
            n = 8;
            if (qemu_guest_getrandom(out, n, NULL) < 0) {
                memset(out, 0, n);
                status = BT_HARDWARE_FAILURE;
            }
            break;
        case 0x201c: /* LE Read Supported States */
            n = 8;
            memset(out, 0xff, 5);
            out[5] = 3;
            break;
        default: status = sx7_bt_le(bt, opcode, p); break;
        }
    }
    stats->state = (bt->advertising ? BT_ADVERTISING : 0) | (bt->scanning ? BT_SCANNING : 0)
                 | (bt->scan_enable & 1 ? BT_INQUIRY_SCAN : 0)
                 | (bt->scan_enable & 2 ? BT_PAGE_SCAN : 0)
                 | (bt->peer.linked ? BT_PEER_LINK : 0);
    stats->history |= stats->state;
    if (bt->scanning) {
        stats->history |= sx7_bt_reports_enabled(bt) ? BT_REPORTS_ENABLED : BT_REPORTS_MASKED;
    }
    if (opcode == 0x200c && !status && bt->scanning) {
        stats->scan_interval = lduw_le_p(bt->scan_params + 1);
        stats->scan_window = lduw_le_p(bt->scan_params + 3);
        stats->active_scan = bt->scan_params[0];
        stats->filter_duplicates = bt->duplicates;
        stats->scan_starts += !scanning;
    }
    stats->errors += status != 0;
    uint32_t summary = opcode | (uint32_t)data[2] << 16 | (uint32_t)status << 24;
    for (unsigned i = 0; i < sizeof(stats->requests) / sizeof(summary); i++) {
        if (stats->requests[i] == summary) {
            break;
        }
        if (!stats->requests[i]) {
            stats->requests[i] = summary;
            break;
        }
    }
    if (sx7_peer_opcode(opcode)) {
        bt->event[0] = 0x0f;
        bt->event[1] = 4;
        bt->event[2] = status;
        bt->event[3] = 1;
        stw_le_p(bt->event + 4, opcode);
        bt->sent = 0;
        bt->size = 6;
        return true;
    }
    /* Command Complete is never masked. */
    bt->event[0] = 0x0e;
    bt->event[1] = n + 4;
    bt->event[2] = 1;
    stw_le_p(bt->event + 3, opcode);
    bt->event[5] = status;
    bt->sent = 0;
    bt->size = n + 6;
    return true;
}

/* A long reply can span many interrupt reads. Retain its unread suffix
 * until the last transfer, including when the host supplied a short TD. */
static unsigned sx7_bt_read(SX7Bluetooth *bt, SX7BluetoothStatus *stats,
                            uint8_t *dest, size_t capacity)
{
    /* Interleave only at event boundaries. A command can arrive while
     * the host still has a partial asynchronous report to collect. */
    if (bt->peer.pos || (!bt->size && !bt->report_offset && (bt->peer.pending || bt->peer.credit))) {
        return sx7_peer_event(&bt->peer, stats, dest, capacity);
    }
    if (bt->report_size && (bt->report_offset || !bt->size)) {
        unsigned take = MIN(capacity, bt->report_size - bt->report_offset);
        memcpy(dest, bt->report + bt->report_offset, take);
        bt->report_offset += take;
        if (bt->report_offset == bt->report_size) {
            bt->report_size = bt->report_offset = 0;
            stats->reports++;
            stats->events++;
        }
        return take;
    }
    unsigned n = bt->size - bt->sent;
    if (n > capacity) {
        n = capacity;
    }
    if (n) {
        memcpy(dest, bt->event + bt->sent, n);
        bt->sent += n;
        if (bt->sent == bt->size) {
            bt->sent = bt->size = 0;
            stats->events++;
        }
    }
    return n;
}

#endif
