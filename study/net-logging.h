// SPDX-License-Identifier: GPL-2.0-or-later
// Generated offline pages only. One private diagnostic pipe per role.
// No contents of a log line, command line, page or IPC are passed upstream.
// Do not install this instrumented launcher in a desktop image.
#pragma once

struct lab_pipe {
    int writer;
    unsigned used;
    char line[1024];
};
static struct lab_pipe diagnostic[ROLES];

#ifdef LUMO_NET_HOPS
#include <sys/ioctl.h>
static long long initialized;
static unsigned snapshots;

static void lab_timeout(int *timeout) {
    if (!initialized || snapshots >= 2) return;
    static const int delay[] = {
#ifdef LUMO_FAST_CONTROL
        100, 300
#else
        3000, 5500
#endif
    };
    long long left = initialized + delay[snapshots] - now_ms();
    if (left <= 0) {
        char mark = '1' + snapshots++;
        int watch_fd = fds[OBSERVER + NET].fd;
        int bytes = 0;
        if (ioctl(watch_fd, FIONREAD, &bytes)) bytes = -errno;
        int ends[] = {fds[UI_LOG].fd, fds[NET_LOG].fd, watch_fd};
        int done = 0;
        for (int i = 0; i < 3; ++i)
            if (send(ends[i], &mark, 1, MSG_NOSIGNAL | MSG_DONTWAIT) == 1)
                done |= 1 << i;
        dprintf(2, "PROBE launch=%lld mark=%u age=%lld watch_bytes=%d mask=%d\n",
                epoch, snapshots, now_ms() - initialized, bytes, done);
        if (snapshots >= 2) return;
        left = initialized + delay[snapshots] - now_ms();
    }
    if (*timeout < 0 || left < *timeout) *timeout = left > 0 ? (int)left : 0;
}
#endif

static void lab_open(int slot) {
    int ends[2];
#ifdef LUMO_NET_HOPS
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, ends));
#else
    CHECK(pipe2(ends, O_CLOEXEC | O_NONBLOCK));
#endif
    diagnostic[slot].writer = ends[1];
    watch(slot == UI ? UI_LOG : NET_LOG, ends[0]);
}

// Only accept known messages. Log a fixed event when each line reaches
// the supervisor. The initialization log precedes the IPC acknowledgment.
static void lab_label(int slot, const char *line) {
#ifdef LUMO_NET_HOPS
    int role, mark, type, a, b, c, d, e, f, g, h;
#ifdef LUMO_NET_STACKS
    unsigned lo, hi, off;
    char image[96];
    if (slot == NET && sscanf(line, "KMAP %x %x %x %95[a-zA-Z0-9_+.-]", &lo, &hi,
                              &off, image) == 4) {
        dprintf(2, "KMAP launch=%lld %x %x %x %s\n", epoch, lo, hi, off, image);
        return;
    }
#endif
    char kernel[49];
    if (sscanf(line, "KWAIT %d %d %d %48[a-zA-Z0-9_]", &role, &mark, &a, kernel) == 4 &&
        ((role == NET && slot == NET) || (role == 1 && slot == UI))) {
        dprintf(2, "KWAIT launch=%lld role=%d mark=%d tid=%d name=%s\n",
                epoch, role, mark, a, kernel);
        return;
    }
    if (sscanf(line, "HOP %d %d %d %d %d %d %d %d %d %d %d", &role, &mark, &type,
               &a, &b, &c, &d, &e, &f, &g, &h) == 11 && (role == slot || (slot == UI && role == 1))) {
        dprintf(2, "HOP launch=%lld ms=%lld role=%d mark=%d kind=%d %d %d %d %d %d %d %d %d\n",
                epoch, now_ms() - epoch, role, mark, type, a, b, c, d, e, f, g, h);
        return;
    }
#endif
    static const struct {
        int slot;
        const char *text;
        const char *event;
    } labels[] = {
        {NET, "NetworkProcess::initializeNetworkProcess: Presenting", "init-before-reply"},
        {NET, "NetworkProcess::createNetworkConnectionToWebProcess: Create ", "create-begin"},
        {NET, "NetworkProcess::createNetworkConnectionToWebProcess: Finished", "create-finished"},
        {NET, "NetworkProcess::createNetworkConnectionToWebProcess: Handed", "create-handoff"},
        {UI, "NetworkProcessProxy::didBecomeUnresponsive:", "net-watchdog"},
        {UI, "NetworkProcessProxy::didFinishLaunching", "net-launch"},
        {UI, "NetworkProcessProxy::getNetworkProcessConnection: Taking", "net-connect-request"},
        {UI, "NetworkProcessProxy::getNetworkProcessConnection: connection identifier is empty", "net-empty"},
        {UI, "NetworkProcessProxy::didClose ", "net-close"},
    };
    for (unsigned i = 0; i < sizeof labels / sizeof labels[0]; ++i) {
        if (slot == labels[i].slot && strstr(line, labels[i].text)) {
#ifdef LUMO_NET_HOPS
            if (!initialized && !strcmp(labels[i].event, "init-before-reply"))
                initialized = now_ms();
#if defined(LUMO_NET_STACKS) && !defined(LUMO_FAST_CONTROL)
            if (!strcmp(labels[i].event, "create-handoff")) snapshots = 2;
#endif
#endif
            event(slot, labels[i].event, 0);
            return;
        }
    }
}

static void lab_drain(int slot) {
    int index = slot == UI ? UI_LOG : NET_LOG;
    struct lab_pipe *p = &diagnostic[slot];
    // Bound each turn even if the diagnostics get noisy.
    for (int k = 0; k < 4; ++k) {
        char bytes[4096];
        ssize_t len = read(fds[index].fd, bytes, sizeof bytes);
        if (len <= 0)
            break;
        for (ssize_t i = 0; i < len; ++i) {
            if (bytes[i] == '\n') {
                if (p->used < sizeof p->line) {
                    p->line[p->used] = 0;
                    lab_label(slot, p->line);
                }
                p->used = 0;
            } else if (p->used < sizeof p->line)
                p->line[p->used++] = bytes[i];
        }
    }
}

// Observe an already-failed attempt before teardown would kill the
// worker. An exit during this interval is distinct from an earlier exit.
static void lab_finish(pid_t *pid) {
    long long deadline = now_ms() + 500;
    int status;
    event(NET, "failed-attempt", 0);
    while (*pid > 0) {
        lab_drain(UI);
        lab_drain(NET);
        pid_t child = waitpid(*pid, &status, WNOHANG);
        if (child == *pid) {
            event(NET, WIFEXITED(status) ? "late-exit" : "late-signal",
                  WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
            *pid = 0;
            return;
        }
        if (child < 0 && errno != EINTR)
            break;
        if (now_ms() >= deadline)
            break;
        usleep(5000);
    }
    if (*pid > 0)
        event(NET, "sandbox-still-live", 0);
}
