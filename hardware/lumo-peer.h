/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One simulated LE peripheral. No host radio, external traffic or bonding. */
#ifndef SX7_PEER_H
#define SX7_PEER_H

enum {
    SX7_PEER_HANDLE = 0x40, SX7_ATT_MTU = 23, SX7_PEER_EVENTS = 4,
    BT_PHONE_PRIMARY = 4, BT_PHONE_WEAK, BT_PHONE_NEAR, BT_PHONE_LIMIT,
    BT_PHONE_FAINT, BT_PHONE_PROFILE, BT_PHONE_WIDE, BT_PHONE_V80,
    BT_PHONE_LAST = BT_PHONE_V80
};

typedef struct {
    bool linked, offered, used;  /* one link per virtual phone selection */
    bool wide;                   /* latch the attribute layout at connection time */
    unsigned selection;
    uint8_t events[SX7_PEER_EVENTS][21], acl[8 + SX7_ATT_MTU];
    unsigned first, pending, pos, acl_pos, acl_size;
    unsigned credit;
} SX7Peer;

static bool sx7_peer_opcode(uint16_t op)
{
    return op == 0x200d || op == 0x2016 || op == 0x0406 || op == 0x2013;
}

/* One outstanding command, one LE link. Never report a connection to
 * anything other than the explicitly selected virtual peripheral. */
static unsigned sx7_peer_command(SX7Peer *peer, SX7BluetoothStatus *s,
                                 const uint8_t *id, const uint8_t *mask,
                                 uint8_t le, uint16_t op, const uint8_t *p)
{
    /* Command Status returns the command credit before the host reads
     * the asynchronous completion. Keep those completions in order.
     * The queue bound is a simulator limit for this one-link model. */
    if (peer->pending == SX7_PEER_EVENTS) {
        return BT_DISALLOWED;
    }
    uint8_t *e = peer->events[(peer->first + peer->pending) % SX7_PEER_EVENTS];
    memset(e, 0, sizeof(peer->events[0]));
    if (op == 0x200d) {
        unsigned mode = qatomic_load_acquire(&s->beacon);
        if (!s->configured || peer->linked || peer->used || !peer->offered ||
            mode != peer->selection || mode < BT_PHONE_PRIMARY || mode > BT_PHONE_LAST) {
            return BT_DISALLOWED;
        }
        if (p[4] || memcmp(p + 5, id, 7)) {
            s->unmatched++;
            return BT_UNSUPPORTED;
        }
        unsigned interval = lduw_le_p(p), window = lduw_le_p(p + 2);
        if (interval > 0x4000 || window < 4 || window > interval || p[12] > 1) {
            return BT_BAD_PARAMETER;
        }
    } else if (!peer->linked || lduw_le_p(p) != SX7_PEER_HANDLE) {
        return 0x02; /* Unknown Connection Identifier */
    }
    if (op == 0x0406) {
        if (p[2] != 0x13 && p[2] != 0x14 && p[2] != 0x15 && p[2] != 0x1a &&
            p[2] != 0x29 && p[2] != 0x3b && p[2] != 0x05) {
            return BT_BAD_PARAMETER;
        }
        peer->linked = false;
        peer->acl_pos = peer->acl_size = 0;
        s->drops++;
        if (mask[0] & 0x10) {
            e[0] = 5;
            e[1] = 4;
            stw_le_p(e + 3, SX7_PEER_HANDLE);
            e[5] = 0x16; /* local termination */
            peer->pending++;
        }
        return 0;
    }
    e[0] = 0x3e;
    if (op == 0x2016) {
        e[1] = 12;
        e[2] = 4; /* LE Read Remote Features Complete */
        stw_le_p(e + 4, SX7_PEER_HANDLE);
    } else {
        bool create = op == 0x200d;
        const uint8_t *params = p + (create ? 13 : 2);
        unsigned low = lduw_le_p(params), high = lduw_le_p(params + 2);
        unsigned latency = lduw_le_p(params + 4), timeout = lduw_le_p(params + 6);
        if (low < 6 || high > 3200 || low > high || latency > 499 ||
            timeout < 10 || timeout > 3200 || timeout * 4 <= high * (1 + latency)) {
            return BT_BAD_PARAMETER;
        }
        e[1] = create ? 19 : 10;
        e[2] = create ? 1 : 3; /* LE Connection [Update] Complete */
        stw_le_p(e + 4, SX7_PEER_HANDLE);
        if (create) {
            peer->linked = peer->used = true;
            peer->wide = peer->selection >= BT_PHONE_WIDE;
            s->links++;
            memcpy(e + 7, id, 7);
        }
        unsigned start = create ? 14 : 6;
        stw_le_p(e + start, low);
        memcpy(e + start + 2, params + 4, 4);
    }
    if ((mask[7] & 0x20) && (le & (1u << (e[2] - 1)))) {
        peer->pending++;
    } else {
        s->masked++;
    }
    return 0;
}

static unsigned sx7_peer_event(SX7Peer *peer, SX7BluetoothStatus *s, uint8_t *dest, size_t capacity)
{
    uint8_t *e = peer->events[peer->first];
    if (!peer->pending && peer->credit) {
        /* Return all the LE credits consumed since the previous event. */
        const uint8_t completed[] = { 0x13, 5, 1, SX7_PEER_HANDLE, 0, peer->credit, 0 };
        memcpy(e, completed, sizeof(completed));
        peer->pending++;
        peer->credit = 0;
    }
    if (!peer->pending) {
        return 0;
    }
    unsigned size = 2 + e[1];
    unsigned n = MIN(capacity, size - peer->pos);
    memcpy(dest, e + peer->pos, n);
    peer->pos += n;
    if (n && peer->pos == size) {
        peer->pos = 0;
        peer->first = (peer->first + 1) % SX7_PEER_EVENTS;
        peer->pending--;
        s->events++;
    }
    return n;
}

/* The attributes form an untrusted discovery fixture. Only
 * metadata is readable. No application values, CCCD state or identity. */
static const uint8_t sx7_s0[16] = {
    0xa8, 0x2e, 0xed, 0x9b, 0x10, 0xf8, 0xf6, 0x91, 0x5d, 0x4b, 0xc1, 0xcb, 0xa5, 0xdb, 0xa3, 0x69
};
static const uint8_t sx7_c0[16] = {
    0xd2, 0x43, 0x98, 0x2b, 0x07, 0xe1, 0xac, 0x92, 0xb3, 0x63, 0x10, 0x27, 0x00, 0x2c, 0x59, 0x9d
};

enum {
    LAB_SERVICE = 1, LAB_C0_DECL = 2, LAB_C0 = 3,
    LAB_CCCD = 4, LAB_C255 = 6, LAB_WIDE_C255 = 246
};

/* Service 1. Each notification channel takes three consecutive handles
 * (declaration, value and descriptor). C255 takes the last two. */
static void sx7_characteristic(uint8_t *uuid, unsigned value, unsigned last)
{
    memcpy(uuid, sx7_c0, 16);
    uuid[12] = value == last ? 255 : (value - LAB_C0) / 3;
}

static unsigned sx7_att_error(uint8_t *r, uint8_t op, unsigned handle, unsigned error)
{
    r[0] = 1;
    r[1] = op;
    stw_le_p(r + 2, handle);
    r[4] = error;
    return 5;
}

/* Observe the request method, target category and length. The first
 * non-discovery access stops at the attribute boundary. No write body
 * is interpreted, copied, persisted or acknowledged as successful. */
static unsigned sx7_att(SX7BluetoothStatus *s, uint8_t *r, const uint8_t *a, unsigned n, bool wide)
{
    if (!n || n > SX7_ATT_MTU) {
        return 0;
    }
    uint8_t op = a[0];
    unsigned last = wide ? LAB_WIDE_C255 : LAB_C255;
    unsigned h = n >= 3 ? lduw_le_p(a + 1) : 0;
    bool access = op == 0x0a || op == 0x0c || op == 0x12 || op == 0x52 || op == 0x16;
    unsigned slot = !access ? 0 : h == LAB_C0 ? 1 : h == LAB_CCCD ? 2 : h == last ? 3 : 0;
    s->att_count++;
    if (op == 2 && n == 3 && h >= SX7_ATT_MTU) {
        r[0] = 3;
        stw_le_p(r + 1, SX7_ATT_MTU);
        return 3;
    }
    if (access) {
        s->last_access = op | n << 8 | slot << 16;
        s->boundary++;
        return (op & 0x40) ? 0 : sx7_att_error(r, op, h, op < 0x12 ? 2 : 3);
    }
    if (op != 0x10 && op != 8 && op != 6 && op != 4) {
        return (op & 0x40) ? 0 : sx7_att_error(r, op, 0, 6);
    }
    if ((op == 4 && n != 5) || (op == 6 && n < 7) ||
        ((op == 8 || op == 0x10) && n != 7 && n != 21)) {
        return sx7_att_error(r, op, 0, 4);
    }
    unsigned end = lduw_le_p(a + 3);
    unsigned type = n >= 7 ? lduw_le_p(a + 5) : 0;
    if (!h || h > end) {
        return sx7_att_error(r, op, h, 1);
    }
    if (h == LAB_SERVICE && type == 0x2800) {
        if (op == 6 && n == 23 && !memcmp(a + 7, sx7_s0, 16)) {
            r[0] = 7;
            stw_le_p(r + 1, h);
            stw_le_p(r + 3, last);
            s->service++;
            return 5;
        }
        if (op == 0x10 && n == 7) {
            r[0] = 0x11;
            r[1] = 20;
            stw_le_p(r + 2, h);
            stw_le_p(r + 4, last);
            memcpy(r + 6, sx7_s0, 16);
            s->service++;
            return 22;
        }
    }
    if (op == 8 && n == 7 && type == 0x2803) {
        unsigned decl = LAB_C0_DECL + (h / 3) * 3;
        if (decl < last && end >= decl) {
            r[0] = 9;
            r[1] = 21;
            stw_le_p(r + 2, decl);
            r[4] = decl + 1 == last ? 0x0c : 0x1a;
            stw_le_p(r + 5, decl + 1);
            sx7_characteristic(r + 7, decl + 1, last);
            s->declarations++;
            return 23;
        }
    }
    if (op == 4 && h <= last) {
        r[0] = 5;
        stw_le_p(r + 2, h);
        if (h % 3 == 0) {
            r[1] = 2;
            sx7_characteristic(r + 4, h, last);
            return 20;
        }
        /* Find Information can pack adjacent 16-bit types together.
         * Stop before a 128-bit value or the requested end handle. */
        r[1] = 1;
        unsigned count = 2;
        while (h <= last && h <= end && h % 3 && count + 4 <= SX7_ATT_MTU) {
            bool descriptor = h >= LAB_CCCD && h % 3 == 1;
            stw_le_p(r + count, h);
            stw_le_p(r + count + 2, h == LAB_SERVICE ? 0x2800 : descriptor ? 0x2902 : 0x2803);
            s->descriptors += descriptor;
            count += 4;
            h++;
        }
        return count;
    }
    return sx7_att_error(r, op, h, 0x0a); /* Attribute Not Found */
}

/* A complete ATT request fits the 27-byte LE ACL buffer, even on the
 * full-speed USB companion. Unsupported L2CAP CIDs get no data. */
static void sx7_peer_out(SX7Peer *peer, SX7BluetoothStatus *s, const uint8_t *b, unsigned n)
{
    if (!peer->linked || peer->credit >= BT_LE_COUNT || peer->acl_size) {
        s->ignored++;
        return;
    }
    peer->credit++;
    if (n < 9 || n > 8 + SX7_ATT_MTU ||
        (lduw_le_p(b) & ~0x2000) != SX7_PEER_HANDLE ||
        lduw_le_p(b + 2) != n - 4 || lduw_le_p(b + 4) != n - 8 ||
        lduw_le_p(b + 6) != 4) {
        s->ignored++;
        return;
    }
    uint8_t *r = peer->acl;
    unsigned count = sx7_att(s, r + 8, b + 8, n - 8, peer->wide);
    if (count) {
        stw_le_p(r, 0x2000 | SX7_PEER_HANDLE);
        stw_le_p(r + 2, 4 + count);
        stw_le_p(r + 4, count);
        stw_le_p(r + 6, 4);
        peer->acl_size = count + 8;
        peer->acl_pos = 0;
    }
}

static unsigned sx7_peer_in(SX7Peer *peer, uint8_t *dest, size_t capacity)
{
    unsigned n = MIN(capacity, peer->acl_size - peer->acl_pos);
    memcpy(dest, peer->acl + peer->acl_pos, n);
    peer->acl_pos += n;
    if (peer->acl_pos == peer->acl_size) {
        peer->acl_size = peer->acl_pos = 0;
    }
    return n;
}
#endif
