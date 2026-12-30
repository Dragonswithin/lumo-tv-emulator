// SPDX-License-Identifier: GPL-2.0-or-later
// LUMO_DESKTOP only. A relay asks for its single slot before handing the
// WebKit connection to the existing worker. No commands, paths or descriptor
// transfers on the observer sockets. Their only authority is ending this tab.
#pragma once
#include "ipc.h"

static const char *const watch_path[ROLES] = {NULL, "/run/web-watch", "/run/net-watch"};

#ifdef LUMO_RELAY
static int ask_slot(int role) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    CHECK(fd);
    struct sockaddr_un a = where(watch_path[role]);
    CHECK(connect(fd, (struct sockaddr *)&a, sizeof a));
    if (peer_uid(fd) != 0)
        _exit(36);
    // A duplicate never receives a grant. The supervisor ends the tab.
    char grant;
    ssize_t n;
    do
        n = recv(fd, &grant, 1, 0);
    while (n < 0 && errno == EINTR);
    if (n != 1 || grant != 'Y')
        _exit(35);
    return fd;
}
#else
#include <sys/signalfd.h>
#include <time.h>

enum { NET_LOST = 82, WEB_LOST = 83, MONITOR_ERROR = 86 };
static int gates[ROLES] = {-1, -1, -1};
static struct timespec epoch;

static void event(int role, const char *side, int code) {
    static unsigned order;
    static const char *const names[] = {"view", "web", "net", "other"};
    struct timespec now;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &now));
    long long age = (now.tv_sec - (long long)epoch.tv_sec) * 1000000000 +
                    now.tv_nsec - epoch.tv_nsec;
    dprintf(2, "worker order=%u ms=%lld role=%s event=%s code=%d\n",
            ++order, age / 1000000, names[role], side, code);
}

static void prepare_gates(void) {
    CHECK(clock_gettime(CLOCK_MONOTONIC, &epoch));
    for (int r = WEB; r <= NET; ++r) {
        struct sockaddr_un a = where(watch_path[r]);
        int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        CHECK(fd);
        CHECK(bind(fd, (struct sockaddr *)&a, sizeof a));
        CHECK(chown(watch_path[r], UI_UID, UI_UID));
        CHECK(chmod(watch_path[r], 0600));
        CHECK(listen(fd, 1));
        gates[r] = fd;
    }
}

static int lost(int role) {
    return role == NET ? NET_LOST : WEB_LOST;
}

static int supervise_roles(pid_t pids[ROLES], const volatile sig_atomic_t *stop_requested) {
    // Block only in the parent after fork. Check waitpid before sleeping
    // in case a child exited before signals were blocked.
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    CHECK(sigprocmask(SIG_BLOCK, &mask, NULL));
    int signals = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    CHECK(signals);
    struct pollfd fds[2 * ROLES] = {
        [UI] = {signals, POLLIN, 0},
        [WEB] = {gates[WEB], POLLIN, 0},
        [NET] = {gates[NET], POLLIN, 0},
        [ROLES] = {-1, 0, 0},
        [ROLES + WEB] = {-1, POLLIN, 0},
        [ROLES + NET] = {-1, POLLIN, 0},
    };
    int used[ROLES] = {0};
    while (!*stop_requested) {
        int status = 0;
        pid_t child = waitpid(-1, &status, WNOHANG);
        if (child < 0 && errno == EINTR)
            continue;
        CHECK(child);
        if (child) {
            int r = UI;
            while (r < ROLES && pids[r] != child)
                ++r;
            int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            event(r, WIFEXITED(status) ? "exit" : "signal", code);
            if (r == ROLES)
                continue;
            pids[r] = 0;
            if (r == UI)
                return code == WEB_LOST || code == NET_LOST ? MONITOR_ERROR : code;
            return lost(r);
        }
        int n = poll(fds, 2 * ROLES, -1);
        if (n < 0 && errno == EINTR)
            continue;
        CHECK(n);
        if (fds[UI].revents) {
            struct signalfd_siginfo sig;
            if (read(signals, &sig, sizeof sig) != sizeof sig)
                return MONITOR_ERROR;
            if (sig.ssi_signo == SIGTERM)
                break;
        }
        for (int r = WEB; r <= NET; ++r) {
            struct pollfd *peer = &fds[ROLES + r];
            if (peer->revents) {
                char byte;
                ssize_t len = recv(peer->fd, &byte, 1, MSG_TRUNC | MSG_DONTWAIT);
                if (len == 1 && byte == 'A' && used[r] == 1) {
                    used[r] = 2;
                    event(r, "connected", 0);
                } else {
                    event(r, len == 1 && byte == 'E' ? "worker-eof" : "relay-eof", 0);
                    close(peer->fd);
                    peer->fd = -1;
                }
            }
            if (!fds[r].revents)
                continue;
            int fd = accept4(gates[r], NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
            CHECK(fd);
            if (peer_uid(fd) != UI_UID)
                return MONITOR_ERROR;
            if (used[r]) {
                event(r, "refused", lost(r));
                return lost(r);
            }
            event(r, "request", 0);
            used[r] = 1;
            peer->fd = fd;
            if (send(fd, "Y", 1, MSG_NOSIGNAL) != 1)
                return lost(r);
        }
    }
    event(UI, "owner-stop", 0);
    return 0;
}
#endif
