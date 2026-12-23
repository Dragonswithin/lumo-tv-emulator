/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Which guest frames native/router-policy.h passes on to the host's network.
 *
 * Each case builds one valid frame and then changes a single field: DHCP, DNS,
 * TCP, UDP, ping and ARP, malformed headers, and the edges of every address
 * range that must stay unreachable. It opens no sockets and starts no router.
 * tests/sx7a_network.c covers the adapters that produce these frames.
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include "../native/router-policy.h"
#include <assert.h>

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
#define PUBLIC 0x08080808u

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = v >> 8;
    p[1] = v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v >> 16);
    put16(p + 2, v);
}

/* A frame from the guest with `size` bytes behind its 20-byte IPv4 header. */
static SX7Packet ipv4(uint8_t protocol, uint32_t to, unsigned size)
{
    SX7Packet p = { .size = 14 + 20 + size };
    uint8_t *ip = p.bytes + 14;
    put16(p.bytes + 12, 0x0800);
    ip[0] = 0x45;
    put16(ip + 2, 20 + size);
    ip[8] = 64;
    ip[9] = protocol;
    put32(ip + 12, GUEST);
    put32(ip + 16, to);
    return p;
}

static SX7Packet udp(uint32_t to, uint16_t from_port, uint16_t port)
{
    SX7Packet p = ipv4(17, to, 11);
    put16(p.bytes + 34, from_port);
    put16(p.bytes + 36, port);
    put16(p.bytes + 38, 11);
    return p;
}

static SX7Packet tcp(uint32_t to, uint16_t port)
{
    SX7Packet p = ipv4(6, to, 20);
    put16(p.bytes + 34, 32100);
    put16(p.bytes + 36, port);
    p.bytes[46] = 0x50;
    return p;
}

/* The shortest ping request: an ICMP header without data. */
static SX7Packet ping(uint32_t to)
{
    SX7Packet p = ipv4(1, to, 8);
    p.bytes[34] = 8;
    return p;
}

static bool sent(SX7Packet p)
{
    return outbound(&p);
}

/* The frame with one byte replaced. */
static bool changed(SX7Packet p, unsigned at, uint8_t value)
{
    assert(at < p.size && p.bytes[at] != value);
    p.bytes[at] = value;
    return outbound(&p);
}

static void addresses(void)
{
    /* First and last address of each unreachable range. */
    static const uint32_t blocked[][2] = {
        {0x00000000, 0x00ffffff}, {0x0a000000, 0x0a000201}, {0x0a000204, 0x0affffff},
        {0x64400000, 0x647fffff}, {0x7f000000, 0x7fffffff}, {0xa9fe0000, 0xa9feffff},
        {0xac100000, 0xac1fffff}, {0xc0000000, 0xc00000ff}, {0xc0000200, 0xc00002ff},
        {0xc0586300, 0xc05863ff}, {0xc0a80000, 0xc0a8ffff}, {0xc6120000, 0xc613ffff},
        {0xc6336400, 0xc63364ff}, {0xcb007100, 0xcb0071ff}, {0xe0000000, 0xffffffff},
    };
    for (unsigned i = 0; i < COUNT(blocked); i++) {
        for (unsigned end = 0; end < 2; end++) {
            uint32_t inside = blocked[i][end], outside = inside + (end ? 1 : -1);
            assert(!sent(udp(inside, 32100, 443)) && !sent(tcp(inside, 443)) && !sent(ping(inside)));
            /* The ranges at both ends of the address space have one neighbor each,
             * and those around the subnet end at the router and the resolver. */
            if (outside + 1 > 1 && outside != ROUTER && outside != RESOLVER) {
                assert(sent(udp(outside, 32100, 443)) && sent(tcp(outside, 443)) && sent(ping(outside)));
            }
        }
    }
}

static void services(void)
{
    assert(sent(udp(RESOLVER, 32100, 53)));
    assert(!sent(udp(RESOLVER, 32100, 54)) && !sent(udp(ROUTER, 32100, 53)));
    assert(!sent(tcp(ROUTER, 443)) && !sent(tcp(RESOLVER, 443)));
    /* A lease request comes from address zero or from the lease itself. */
    for (unsigned i = 0; i < 2; i++) {
        uint32_t to = i ? ROUTER : 0xffffffff;
        SX7Packet p = udp(to, 68, 67);
        assert(sent(p));
        put32(p.bytes + 26, 0);
        assert(sent(p));
        put32(p.bytes + 26, GUEST + 1);
        assert(!sent(p));
        assert(!sent(udp(to, 68, 66)) && !sent(udp(to, 69, 67)));
    }
}

static void pings(void)
{
    const uint32_t reachable[] = {ROUTER, RESOLVER, PUBLIC};
    for (unsigned i = 0; i < COUNT(reachable); i++) {
        SX7Packet p = ping(reachable[i]);
        assert(sent(p));
        assert(!changed(p, 34, 0) && !changed(p, 34, 5) && !changed(p, 34, 13));
        assert(!changed(p, 35, 1));    /* No code is defined for a request. */
        assert(!changed(p, 29, 16));   /* Not the guest's address. */
        assert(!changed(p, 20, 0x20)); /* The first fragment of a longer one. */
        assert(!changed(p, 17, 27));   /* Shorter than its own header. */
    }
}

static void headers(void)
{
    const SX7Packet frames[] = {udp(PUBLIC, 32100, 443), tcp(PUBLIC, 443), ping(PUBLIC)};
    for (unsigned i = 0; i < COUNT(frames); i++) {
        SX7Packet p = frames[i];
        assert(sent(p));
        assert(!changed(p, 14, 0x46) && !changed(p, 14, 0x65)); /* Options, version 6 */
        assert(!changed(p, 21, 1));                             /* A later fragment */
        assert(!changed(p, 17, p.bytes[17] + 1));               /* Longer than the frame */
        assert(!changed(p, 23, 2));                             /* Another protocol */
        assert(!changed(p, 12, 0x86));                          /* Another frame type */
        assert(changed(p, 20, 0x40));                           /* "Do not fragment" is fine. */
        subnet = 0x0a000300;
        assert(!sent(p));                                       /* The other adapter's guest */
        subnet = 0x0a000200;
        p.size = SX7_MTU;
        assert(sent(p));
        p.size++;
        assert(!sent(p));
        p.size = 41;
        assert(!sent(p));
    }
    /* A UDP length that disagrees with IPv4, a short TCP header and a long one. */
    assert(!changed(frames[0], 39, 10) && !changed(frames[0], 39, 12));
    assert(!changed(frames[1], 46, 0x40) && !changed(frames[1], 46, 0x60));
}

static void arp(void)
{
    static const uint8_t request[8] = {0, 1, 8, 0, 6, 4, 0, 1};
    SX7Packet p = { .size = 42 };
    put16(p.bytes + 12, 0x0806);
    memcpy(p.bytes + 14, request, sizeof(request));
    assert(sent(p) && changed(p, 21, 2) && !changed(p, 21, 3));
    for (unsigned at = 14; at < 20; at++) {
        assert(!changed(p, at, 0x55));
    }
    p.size--;
    assert(!sent(p));
}

int main(void)
{
    addresses();
    services();
    pings();
    headers();
    arp();
    return 0;
}
