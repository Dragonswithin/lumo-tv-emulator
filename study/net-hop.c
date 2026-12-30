// SPDX-License-Identifier: GPL-2.0-or-later
// Compiled into the three private --start test executables only. No
// preload, process attachment, payload inspection or descriptor retention.
// A dormant sampler receives two timing marks on a diagnostic socket.
// The original relay's blocking lifetime read stays on the main thread.
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { PORTS = 256, THREADS = 32, INTERESTS = 64 };
static struct port {
    atomic_uint inode, pair, kind;
    atomic_uint sent, last_out, out_control, got, last_in, in_control;
} ports[PORTS];
static struct waiting {
    atomic_int tid, count;
    atomic_uint interest[INTERESTS];
} waits[THREADS];
static int channel, mark;
static unsigned handed;

static unsigned inode(int fd) {
    struct stat st;
    return fstat(fd, &st) ? 0 : (unsigned)st.st_ino;
}

static void track(int fd, unsigned peer, unsigned kind) {
    if ((unsigned)fd >= PORTS) return;
    struct port *p = &ports[fd];
    p->pair = peer;
    p->kind = kind;
    p->inode = inode(fd);
}

#if HOP_ROLE != 1
#include <gio/gio.h>
static _Thread_local struct waiting *mine;
static atomic_uint next;
static __typeof__(g_socket_send_message) *transmit;
static __typeof__(g_socket_receive_message) *receive_packet;
typedef int (*poll_function)(struct pollfd *, nfds_t, int);
typedef int (*pair_function)(int, int, int, int *);

static void note(int fd, int tx, ssize_t bytes, int controls) {
    if ((unsigned)fd >= PORTS || bytes <= 0 || !ports[fd].inode) return;
    struct port *p = &ports[fd];
    if (tx) {
        p->last_out = bytes;
        if (controls > 0) p->out_control += controls;
        p->sent++;
    } else {
        p->last_in = bytes;
        if (controls > 0) p->in_control += controls;
        p->got++;
    }
}

// Only these two GLib calls carry WebKit connection messages on this port.
gssize g_socket_send_message(GSocket *s, GSocketAddress *a, GOutputVector *v,
                             gint n, GSocketControlMessage **c, gint nc, gint flags,
                             GCancellable *cancel, GError **err) {
    gssize r = transmit(s, a, v, n, c, nc, flags, cancel, err);
    int saved = errno;
    note(g_socket_get_fd(s), 1, r, nc);
    errno = saved;
    return r;
}

gssize g_socket_receive_message(GSocket *s, GSocketAddress **a, GInputVector *v,
                                gint n, GSocketControlMessage ***c, gint *nc, gint *flags,
                                GCancellable *cancel, GError **err) {
    gssize r = receive_packet(s, a, v, n, c, nc, flags, cancel, err);
    int saved = errno;
    note(g_socket_get_fd(s), 0, r, r > 0 && nc ? *nc : 0);
    errno = saved;
    return r;
}

static pair_function real_pair;
static poll_function real_poll;
static int (*checked_poll)(struct pollfd *, nfds_t, int, size_t);
__attribute__((constructor)) static void resolve(void) {
    real_pair = dlsym(RTLD_NEXT, "socketpair");
    real_poll = dlsym(RTLD_NEXT, "poll");
    checked_poll = dlsym(RTLD_NEXT, "__poll_chk");
    transmit = dlsym(RTLD_NEXT, "g_socket_send_message");
    receive_packet = dlsym(RTLD_NEXT, "g_socket_receive_message");
    if (!real_pair || !real_poll || !checked_poll || !transmit || !receive_packet) _exit(79);
}

int socketpair(int family, int type, int protocol, int pair[2]) {
    pair_function call = real_pair ? real_pair : (pair_function)dlsym(RTLD_NEXT, "socketpair");
    int r = call(family, type, protocol, pair);
    int saved = errno;
    if (!r && family == AF_UNIX && (type & 15) == SOCK_SEQPACKET) {
        track(pair[0], inode(pair[1]), 1);
        track(pair[1], inode(pair[0]), 1);
    }
    errno = saved;
    return r;
}

static void interests(struct pollfd *fds, nfds_t n, size_t size) {
    if (!mine) {
        unsigned index = next++;
        if (index < THREADS) {
            mine = &waits[index];
            mine->tid = syscall(SYS_gettid);
        }
    }
    if (mine && n <= size / sizeof *fds) {
        for (unsigned i = 0; i < n && i < INTERESTS; ++i)
            atomic_store_explicit(&mine->interest[i], (unsigned)fds[i].fd << 16 |
                                  (unsigned short)fds[i].events, memory_order_relaxed);
        mine->count = n;
    }
}

static int watch_poll(struct pollfd *fds, nfds_t n, int ms, size_t size) {
    interests(fds, n, size);
    int r = size == SIZE_MAX ? real_poll(fds, n, ms) : checked_poll(fds, n, ms, size);
    if (mine) mine->count = 0;
    return r;
}

// ARM's 64-bit timespec goes unchanged to the same glibc entry.
typedef int (*ppoll_function)(struct pollfd *, nfds_t, const void *, const sigset_t *);
int precise(struct pollfd *, nfds_t, const void *, const sigset_t *) __asm__("__ppoll64");
int precise(struct pollfd *p, nfds_t n, const void *time, const sigset_t *mask) {
    ppoll_function call = dlsym(RTLD_NEXT, "__ppoll64");
    interests(p, n, SIZE_MAX);
    int r = call(p, n, time, mask);
    if (mine) mine->count = 0;
    return r;
}

// Preserve the fortified call as well as the ordinary GLib poll.
int ordinary(struct pollfd *, nfds_t, int) __asm__("poll");
int ordinary(struct pollfd *p, nfds_t n, int ms) {
    if (!real_poll) return ((poll_function)dlsym(RTLD_NEXT, "poll"))(p, n, ms);
    return watch_poll(p, n, ms, SIZE_MAX);
}

int fortified(struct pollfd *, nfds_t, int, size_t) __asm__("__poll_chk");
int fortified(struct pollfd *p, nfds_t n, int ms, size_t size) {
    if (!checked_poll) resolve();
    return watch_poll(p, n, ms, size);
}
#endif

static void report(int what, int a, int b, int c, int d, int e, int f, int g, int h) {
    char line[200];
    int n = snprintf(line, sizeof line, "HOP %d %d %d %d %d %d %d %d %d %d %d\n",
                     HOP_ROLE, mark, what, a, b, c, d, e, f, g, h);
    if (n > 0 && (unsigned)n < sizeof line)
        (void)send(2, line, n, MSG_NOSIGNAL | MSG_DONTWAIT);
}

static int metadata(int tid, const char *which, char *buf, size_t limit) {
    char path[80];
    snprintf(path, sizeof path, "/proc/self/task/%d/%s", tid, which);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t bytes = read(fd, buf, limit - 1);
    int saved = errno;
    close(fd);
    if (bytes < 0) return -saved;
    buf[bytes] = 0;
    return 0;
}

static void tasks(void) {
    DIR *dir = opendir("/proc/self/task");
    if (!dir) {
        report(3, -errno, 0, 0, 0, 0, 0, 0, 0);
        return;
    }
    struct dirent *de;
    int me = syscall(SYS_gettid);
    while ((de = readdir(dir))) {
        int tid = atoi(de->d_name);
        if (!tid || tid == me) continue;
        char buf[80];
        // Read only the syscall number. Never emit arguments or addresses.
        int call = metadata(tid, "syscall", buf, 8);
        if (!call) call = *buf == 'r' ? -1000 : atoi(buf);
        int w = metadata(tid, "wchan", buf, sizeof buf);
        if (!w) {
            static const char *const names[] = {
                "0", "poll_schedule_timeout", "do_poll", "do_sys_poll", "futex_wait_queue_me",
                "futex_wait", "unix_stream_data_wait", "skb_recv_datagram", "wait_for_more_packets",
                "schedule", "schedule_timeout", "ep_poll", "unix_dgram_recvmsg", "wait_woken",
                "do_select", "pipe_wait", "hrtimer_nanosleep", "wait_for_packet", "SyS_poll",
                "__skb_recv_datagram", "unix_wait_for_peer", "skb_wait_for_more_packets",
                "__skb_wait_for_more_packets", "unix_stream_recvmsg", "sk_wait_data",
            };
            buf[strcspn(buf, "\n")] = 0;
            w = 999;
            for (unsigned i = 0; i < sizeof names / sizeof *names; ++i)
                if (!strcmp(buf, names[i])) w = i;
            if (w == 999) {
                char line[100];
                int len = snprintf(line, sizeof line, "KWAIT %d %d %d %.48s\n", HOP_ROLE,
                                   mark, tid, buf);
                if (len > 0 && (unsigned)len < sizeof line)
                    (void)send(2, line, len, MSG_NOSIGNAL | MSG_DONTWAIT);
            }
        }
        int count = 0;
        for (unsigned i = 0; i < THREADS; ++i) {
            if (waits[i].tid != tid) continue;
            count = waits[i].count;
            for (int j = 0; j < count && j < INTERESTS; ++j) {
                unsigned v = waits[i].interest[j];
                report(4, tid, (short)(v >> 16), v & 65535, 0, 0, 0, 0, 0);
            }
        }
        report(3, tid, call, w, count, 0, 0, 0, 0);
    }
    closedir(dir);
}

#if HOP_ROLE == 2 && defined(LUMO_NET_STACKS)
#include "net-stacks.h"
#endif

static void snapshot(void) {
    report(0, handed, 0, 0, 0, 0, 0, 0, 0);
    for (int fd = 3; fd < PORTS; ++fd) {
        struct port *p = &ports[fd];
        if (!p->inode || inode(fd) != p->inode) continue;
        int bytes = 0;
        if (ioctl(fd, FIONREAD, &bytes)) bytes = -errno;
        struct pollfd test = {fd, POLLIN | POLLRDHUP, 0};
        int r = syscall(SYS_poll, &test, 1, 0);
        report(1, fd, p->inode, p->pair, p->kind, bytes, r < 0 ? -errno : test.revents, 0, 0);
        report(2, fd, p->sent, p->last_out, p->out_control, p->got, p->last_in, p->in_control, 0);
    }
    if (HOP_ROLE != 0) tasks();
#if HOP_ROLE == 2 && defined(LUMO_NET_STACKS)
    net_stacks();
#endif
    report(5, 0, 0, 0, 0, 0, 0, 0, 0);
}

static void *observe(void *unused) {
    for (int i = 1; i <= 2; ++i) {
        struct pollfd p = {channel, POLLIN, 0};
        int r;
        do r = syscall(SYS_poll, &p, 1, -1); while (r < 0 && errno == EINTR);
        char byte;
        if (r != 1 || recv(channel, &byte, 1, MSG_DONTWAIT) != 1 || byte != '0' + i) break;
        mark = i;
        snapshot();
    }
    return NULL;
}

static void start(int control) {
    channel = control;
    pthread_t helper;
    if (pthread_create(&helper, NULL, observe, NULL)) _exit(79);
    pthread_detach(helper);
}

#if HOP_ROLE == 1
void lab_relay(unsigned original, int ch, int watch) {
    if ((unsigned)ch >= PORTS || (unsigned)watch >= PORTS || getuid() != 26189) _exit(79);
    handed = original;
    track(ch, 0, 3);
    track(watch, 0, 4);
    // One transfer with one descriptor, one Y, then one A to the watcher.
    ports[ch].sent = ports[ch].out_control = ports[ch].got = ports[ch].last_in = 1;
    ports[ch].last_out = 8;
    ports[watch].sent = ports[watch].last_out = ports[watch].got = ports[watch].last_in = 1;
    start(watch);
}
#elif HOP_ROLE == 2
extern int network_main(int, char **) __asm__("_ZN6WebKit18NetworkProcessMainEiPPc");
int main(int argc, char **argv) {
    if (argc != 3 || getuid() != 26191) return 79;
    int ipc = atoi(argv[2]);
    handed = inode(ipc);
    for (int i = 3; i <= 16; ++i) {
        int fd = i == 16 ? ipc : i;
        int type;
        socklen_t n = sizeof type;
        if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &n) || type != SOCK_SEQPACKET) continue;
        track(fd, 0, fd == ipc ? 1 : 3);
        if (fd != ipc) {
            ports[fd].sent = ports[fd].last_out = ports[fd].got = ports[fd].in_control = 1;
            ports[fd].last_in = 8;
        }
    }
    if ((unsigned)ipc >= PORTS || !ports[ipc].inode) return 79;
    start(2);
    return network_main(argc, argv);
}
#else
extern int __real_main(int, char **);
int __wrap_main(int argc, char **argv) {
    if (getuid() != 26189) return 79;
    start(2);
    return __real_main(argc, argv);
}
#endif
