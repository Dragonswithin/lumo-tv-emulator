/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional user-mode IPv4 uplink for one virtual adapter (lumo-router).
 *
 * sim/network.py starts one copy per enabled adapter, only when the user
 * chooses a network for the session. Arguments are the inherited fd of the
 * adapter's 1 MiB shared memory file (the same sx7lan or sx7wifi file the
 * ARM engine maps, sealed against resizing) and "ethernet" or "wifi". The
 * frame rings and counters in that file are defined by hardware/lumo-net.h:
 * this process consumes `to_host`, produces `to_device`, owns the
 * packets..tcp counters and sets `active` once its NAT is ready.
 *
 * libslirp provides NAT, DHCP and DNS forwarding. native/router-policy.h
 * filters every guest frame first. There is no tap, bridge, inbound port
 * forwarding or host loopback. The launcher runs this program in its own
 * Bubblewrap namespace whose only host access is the network and
 * /etc/resolv.conf. It exits when the parent dies (PR_SET_PDEATHSIG) or on
 * any setup error, which the launcher reports as a stopped uplink.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <slirp/libslirp.h>
#include "router-policy.h"

static struct pollfd fds[2048];
static int used;

static int add_socket(int fd, int events, void *opaque)
{
    (void)opaque;
    if (used == (int)(sizeof(fds) / sizeof(fds[0]))) {
        return -1;
    }
    fds[used] = (struct pollfd) { .fd = fd,
        .events = (events & SLIRP_POLL_IN ? POLLIN : 0) | (events & SLIRP_POLL_OUT ? POLLOUT : 0)
            | (events & SLIRP_POLL_PRI ? POLLPRI : 0) };
    return used++;
}

static int results(int n, void *opaque)
{
    (void)opaque;
    if (n < 0 || n >= used) {
        return SLIRP_POLL_ERR;
    }
    short r = fds[n].revents;
    return (r & POLLIN ? SLIRP_POLL_IN : 0) | (r & POLLOUT ? SLIRP_POLL_OUT : 0)
        | (r & POLLPRI ? SLIRP_POLL_PRI : 0) | (r & POLLHUP ? SLIRP_POLL_HUP : 0)
        | (r & (POLLERR | POLLNVAL) ? SLIRP_POLL_ERR : 0);
}

static int64_t clock_ns(void *opaque)
{
    (void)opaque;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static void notify(void *opaque)
{
    (void)opaque;
}

static void socket_changed(int fd, void *opaque)
{
    (void)fd;
    (void)opaque;
}

static void guest_error(const char *message, void *opaque)
{
    (void)message;
    ((SX7Net *)opaque)->filtered++;
}

/* Count replies by kind for the desktop's link status. A full ring drops the
 * frame, as a busy MAC would; TCP retransmits it. */
static ssize_t to_device(const void *frame, size_t size, void *opaque)
{
    SX7Net *link = opaque;
    const uint8_t *p = frame;
    if (sx7_enqueue(&link->to_device, frame, size)) {
        link->replies++;
        if (size >= 42 && be16(p + 12) == 0x800 && p[14] == 0x45) {
            uint32_t src = be32(p + 26);
            if (src == ROUTER && p[23] == 17 && be16(p + 34) == 67) {
                link->dhcp++;
            } else if (src == RESOLVER && be16(p + 34) == 53) {
                link->dns++;
            } else if (public_address(src)) {
                link->inbound++;
                if (size >= 54 && p[23] == 6 && (p[47] & 0x12) == 0x12) {
                    link->tcp++;
                }
            }
        }
    }
    return size;
}

int main(int argc, char **argv)
{
    struct stat info;
    pid_t parent = getppid();
    if (argc != 3 || (strcmp(argv[2], "ethernet") && strcmp(argv[2], "wifi"))) {
        return 1;
    }
    if (!strcmp(argv[2], "wifi")) {
        subnet = 0x0a000300u;
    }
    char *end;
    long fd = strtol(argv[1], &end, 10);
    if (*end || fd < 3 || fd > INT_MAX || prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent
            || fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size != SX7_NET_SIZE
            || fcntl(fd, F_GET_SEALS) != (F_SEAL_GROW | F_SEAL_SHRINK)) {
        return 1;
    }
    SX7Net *link = mmap(NULL, SX7_NET_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (link == MAP_FAILED) {
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    SlirpConfig config = {
        .version = 6, .in_enabled = true, .disable_host_loopback = true,
        .vnetwork.s_addr = htonl(subnet), .vnetmask.s_addr = htonl(0xffffff00),
        .vhost.s_addr = htonl(ROUTER), .vnameserver.s_addr = htonl(RESOLVER),
        .vdhcp_start.s_addr = htonl(GUEST),
    };
    SlirpCb cb = { .send_packet = to_device, .guest_error = guest_error, .clock_get_ns = clock_ns,
                   .register_poll_socket = socket_changed, .unregister_poll_socket = socket_changed,
                   .notify = notify };
    Slirp *slirp = slirp_new(&config, &cb, link);
    if (!slirp) {
        return 1;
    }
    /* Frames queued while offline belong to no connection. */
    sx7_drain(&link->to_host);
    __atomic_store_n(&link->active, 1, __ATOMIC_RELEASE);
    for (;;) {
        SX7Packet frame;
        for (int i = 0; i < SX7_SLOTS && sx7_dequeue(&link->to_host, &frame); i++) {
            link->packets++;
            if (!outbound(&frame)) {
                link->filtered++;
                continue;
            }
            if (be16(frame.bytes + 12) == 0x0800 && public_address(be32(frame.bytes + 30))) {
                link->outbound++;
            }
            slirp_input(slirp, frame.bytes, frame.size);
        }
        /* At most 4 ms between ring polls; the guest side has no doorbell. */
        uint32_t timeout = 4;
        used = 0;
        slirp_pollfds_fill_socket(slirp, &timeout, add_socket, NULL);
        int count = poll(fds, used, (int)timeout);
        if (count < 0 && errno != EINTR) {
            break;
        }
        slirp_pollfds_poll(slirp, count < 0, results, NULL);
    }
    slirp_cleanup(slirp);
    return 1;
}
