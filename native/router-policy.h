/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Outbound policy for the optional user-mode uplink in native/router.c.
 *
 * Each virtual adapter gets its own /24: Ethernet 10.0.2.0, Wi-Fi 10.0.3.0
 * (selected by assigning `subnet`). The router is .2, the resolver .3 and
 * the single DHCP lease .15. outbound() accepts only ARP, DHCP from the
 * guest to the router, DNS to the resolver, ping requests to those two and
 * TCP, UDP and ping requests to public IPv4 addresses. Every other frame is
 * dropped before it reaches libslirp.
 * tests/sx7a_router.c checks this policy without opening sockets.
 */
#ifndef LUMO_ROUTER_POLICY_H
#define LUMO_ROUTER_POLICY_H
#include "../hardware/lumo-net.h"

/* Each adapter has an independent NAT and DHCP lease. */
static uint32_t subnet = 0x0a000200u;
#define ROUTER (subnet + 2)
#define RESOLVER (subnet + 3)
#define GUEST (subnet + 15)

static uint16_t be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)be16(p) << 16) | be16(p + 2);
}

static bool public_address(uint32_t a)
{
    /* Reject local, private, shared, documentation, multicast and special
     * IPv4 space. The two simulated services below terminate in slirp. */
    return a >= 0x01000000 && a < 0xe0000000 && a >> 24 != 10 && a >> 24 != 127
        && (a & 0xffc00000) != 0x64400000 && a >> 16 != 0xa9fe
        && (a & 0xfff00000) != 0xac100000 && a >> 16 != 0xc0a8
        && a >> 8 != 0xc00000 && a >> 8 != 0xc00002 && a >> 8 != 0xc05863
        && (a & 0xfffe0000) != 0xc6120000 && a >> 8 != 0xc63364 && a >> 8 != 0xcb0071;
}

static inline bool outbound(const SX7Packet *frame)
{
    const uint8_t *ip = frame->bytes + 14;
    if (frame->size < 42 || frame->size > SX7_MTU) {
        return false;
    }
    if (be16(frame->bytes + 12) == 0x0806) {
        return be16(ip) == 1 && be16(ip + 2) == 0x800 && ip[4] == 6 && ip[5] == 4
            && (be16(ip + 6) == 1 || be16(ip + 6) == 2);
    }
    if (be16(frame->bytes + 12) != 0x0800 || ip[0] != 0x45
            || be16(ip + 2) > frame->size - 14 || be16(ip + 2) < 28
            || (be16(ip + 6) & 0x3fff) || (ip[9] != 1 && ip[9] != 6 && ip[9] != 17)) {
        return false;
    }
    unsigned length = be16(ip + 2) - 20;
    uint32_t src = be32(ip + 12), dst = be32(ip + 16);
    if (ip[9] == 1) {
        /* Echo requests. The stock TV's connection test pings a time server. */
        return ip[20] == 8 && !ip[21] && src == GUEST
            && (dst == ROUTER || dst == RESOLVER || public_address(dst));
    }
    if (ip[9] == 17 ? be16(ip + 24) != length :
            (length < 20 || ip[32] >> 4 < 5 || (ip[32] >> 4) * 4u > length)) {
        return false;
    }
    uint16_t port = be16(ip + 22);
    if ((dst == 0xffffffff || dst == ROUTER) && ip[9] == 17
            && port == 67 && be16(ip + 20) == 68) {
        return src == 0 || src == GUEST;
    }
    return src == GUEST && ((dst == RESOLVER && port == 53) || public_address(dst));
}

#endif
