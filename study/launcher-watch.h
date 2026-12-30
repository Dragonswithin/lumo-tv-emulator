// SPDX-License-Identifier: GPL-2.0-or-later
// The view and network worker have one slot each. Two isolated WEB slots
// support a provisional page or a spare. Only the launcher owns child PIDs.
//
// WebKit keeps the process of a page that never arrived, and asks for another
// one when somebody goes on to the next address. It also asks for a spare while
// a slow page is still on its way. Both look the same here, so the view says
// when it lets a navigation begin (N) and when its load has started (L). A
// request between the two is for that navigation: the page before it is given
// up and its slot becomes free. Every other request is a spare and can wait.
#pragma once
#include "ipc.h"

static const char *const watch_path[ROLES] = {"/run/commit", "/run/web-watch", "/run/net-watch"};
#define SECOND_WEB "/run/web-next"

#ifdef LUMO_RELAY
static int ask_slot(int role, const char **path) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    CHECK(fd);
    struct sockaddr_un a = where(watch_path[role]);
    CHECK(connect(fd, (struct sockaddr *)&a, sizeof a));
    if (peer_uid(fd) != 0)
        _exit(36);
    char grant;
    ssize_t n;
    do
        n = recv(fd, &grant, 1, 0);
    while (n < 0 && errno == EINTR);
    if (n != 1)
        _exit(35);
    if (grant == 'Z' && role == WEB)
        *path = SECOND_WEB;
    else if (grant != 'Y')
        _exit(35);
    return fd;
}
#else
#include <sys/signalfd.h>
#include <time.h>

enum { NET_LOST = 82, WEB_LOST = 83, MONITOR_ERROR = 86 };
enum { NEXT = ROLES, SLOTS, OTHER = SLOTS };
enum { SIGNALS = ROLES, OBSERVER, READY = OBSERVER + SLOTS,
#ifdef LUMO_NET_OBSERVE
       UI_LOG, NET_LOG,
#endif
       NFDS };
static struct pollfd fds[NFDS];
static long long epoch;
static int sandbox(int role, int listener, int signal_fd, pid_t parent);

static long long now_ms(void) {
    struct timespec t;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &t));
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void event(int slot, const char *what, int code) {
    static unsigned order;
    static const char *const names[] = {"view", "web", "net", "web", "other"};
    dprintf(2, "worker order=%u ms=%lld role=%s event=%s code=%d launch=%lld slot=%d\n",
            ++order, now_ms() - epoch, names[slot], what, code, epoch, slot);
}

static void watch(int index, int fd) {
    if (fds[index].fd >= 0)
        close(fds[index].fd);
    fds[index] = (struct pollfd){fd, POLLIN, 0};
}

static int endpoint(const char *path, int type) {
    struct sockaddr_un a = where(path);
    int fd = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
    CHECK(fd);
    CHECK(bind(fd, (struct sockaddr *)&a, sizeof a));
    CHECK(chown(path, UI_UID, UI_UID));
    CHECK(chmod(path, 0600));
    if ((type & ~SOCK_NONBLOCK) == SOCK_SEQPACKET)
        CHECK(listen(fd, 1));
    return fd;
}

#ifdef LUMO_NET_OBSERVE
#include "net-logging.h"
#endif
static void prepare_gates(void) {
    epoch = now_ms();
#ifdef LUMO_NET_OBSERVE
    // Join to the outer guest's verified NET ancestry. This is the
    // supervisor, not the PID inside the worker's private namespace.
    event(NET, "lab-launch", getpid());
#endif
    for (int i = 0; i < NFDS; ++i)
        fds[i].fd = -1;
#ifdef LUMO_NET_OBSERVE
    lab_open(NET);
    lab_open(UI);
#endif
    for (int r = UI; r <= NET; ++r)
        watch(r, endpoint(watch_path[r], (r == UI ? SOCK_DGRAM : SOCK_SEQPACKET) | SOCK_NONBLOCK));
}

struct pool {
    pid_t *pid;
    sigset_t original;
    int active, starting, retired, waiting, used[SLOTS];
    // A navigation has begun and has no process that we know of. The waiting
    // request is for a navigation and not for a spare. The retired process has
    // never been the page.
    int begun, needed, given_up;
    long long ready_by, retire_by, wait_by, commit_by;
};

// Reuse precisely the original sandbox. Inherit the same cgroup, restore
// the original signal mask and wait for confinement before granting IPC.
static int spawn_web(struct pool *p, int slot) {
    const char *path = slot == WEB ? paths[WEB] : SECOND_WEB;
    if (unlink(path) < 0 && errno != ENOENT)
        return WEB_LOST;
    int listener = endpoint(path, SOCK_SEQPACKET);
    int ready[2];
    CHECK(pipe2(ready, O_CLOEXEC));
    pid_t parent = getpid();
    pid_t child = fork();
    CHECK(child);
    if (!child) {
        CHECK(sigprocmask(SIG_SETMASK, &p->original, NULL));
        _exit(sandbox(WEB, listener, ready[1], parent));
    }
    close(listener);
    close(ready[1]);
    p->pid[slot] = child;
    p->starting = slot;
    p->ready_by = now_ms() + 6000;
    watch(READY, ready[0]);
    event(slot, "spawn", 0);
    return 0;
}

static int grant(struct pool *p, int slot) {
    int fd = fds[OBSERVER + slot].fd;
    if (fd < 0 || send(fd, slot == NEXT ? "Z" : "Y", 1, MSG_NOSIGNAL) != 1)
        return slot == NET ? NET_LOST : WEB_LOST;
    p->used[slot] = 1;
    event(slot, "grant", 0);
    // The initial WebPage exists before the first load. Allow a second
    // process for a provisional navigation even before the first commit.
    if (slot == WEB && !p->active) {
        p->active = WEB;
        event(WEB, "initial", 0);
    }
    return 0;
}

static int offer(struct pool *p, long long now) {
    if (p->waiting < 0 || p->starting)
        return 0;
    int slot = p->active == WEB ? NEXT : WEB;
    if (p->pid[slot] && p->used[slot] && !p->retired && p->needed) {
        // Not at once: on a redirect to another site the network process
        // first takes the load over from this one.
        p->retired = slot;
        p->given_up = 1;
        p->retire_by = now + 500;
        event(slot, "given-up", 0);
    }
    if (p->retired == slot || (p->pid[slot] && p->used[slot])) {
        // Only the end of a process has a limit. A page may take its time.
        if (p->retired == slot && !p->wait_by)
            p->wait_by = now + 4000;
        return 0;
    }
    watch(OBSERVER + slot, p->waiting);
    p->waiting = -1;
    p->wait_by = p->needed = 0;
    return p->pid[slot] ? grant(p, slot) : spawn_web(p, slot);
}

static int request_web(struct pool *p, int fd, long long now) {
    if (p->waiting >= 0) {
        event(WEB, "queue-full", WEB_LOST);
        return WEB_LOST;
    }
    p->waiting = fd;
    p->needed = p->begun;
    // The limit in there allows time to reap the old process even if the spare
    // was requested at commit and we have to kill the old one after two seconds.
    int err = offer(p, now);
    if (p->waiting >= 0)
        event(WEB, "wait", 0);
    return err;
}

static int request(struct pool *p, int role) {
    int fd = accept4(fds[role].fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    CHECK(fd);
    if (peer_uid(fd) != UI_UID)
        return MONITOR_ERROR;
    if (role == NET) {
#ifdef LUMO_NET_OBSERVE
        event(NET, "lab-request", p->used[NET]);
#endif
        if (p->used[NET]) {
            event(NET, "refused", NET_LOST);
            return NET_LOST;
        }
        watch(OBSERVER + NET, fd);
        return grant(p, NET);
    }
    return request_web(p, fd, now_ms());
}

// One message of the view. Only a commit can switch slots. A prewarm alone
// cannot replace the active page. The two web processes never see this socket. Their PIDs
// and the identity of the victim are never supplied by the view.
static int commit(struct pool *p) {
    char change;
    if (recv(fds[UI].fd, &change, 1, MSG_TRUNC) != 1)
        return MONITOR_ERROR;
    if (change == 'N') {
        // A spare that waits is the first that WebKit takes for it.
        p->begun = 1;
        p->needed = p->waiting >= 0;
        return 0;
    }
    p->begun = 0;
    if (change == 'L')
        return 0;
    if (p->active && change == 'S') {
        int next = p->active == WEB ? NEXT : WEB;
        // It arrives after all. A frame's navigation looks like the page's own.
        if (p->given_up && p->retired == next)
            p->retired = p->given_up = p->needed = p->retire_by = p->wait_by = 0;
        if (!p->used[next] || !p->pid[next] || p->retired)
            return WEB_LOST;
        int old = p->active;
        p->active = next;
        p->commit_by = 0;
        event(next, "commit", 0);
        if (p->pid[old]) {
            p->retired = old;
            p->retire_by = now_ms() + 2000;
            event(old, "retire", 0);
        }
    } else if (p->active && change == 'C' && p->pid[p->active])
        event(p->active, "same", 0);
    else
        return WEB_LOST;
    return 0;
}

static void observe(struct pool *p, int slot) {
    char byte;
    ssize_t len = recv(fds[OBSERVER + slot].fd, &byte, 1, MSG_TRUNC | MSG_DONTWAIT);
#ifdef LUMO_NET_OBSERVE
    if (slot == NET && len < 0)
        event(NET, "lab-watch-error", errno);
#endif
    if (len == 1 && byte == 'A' && p->used[slot] == 1) {
        p->used[slot] = 2;
        event(slot, "connected", 0);
    } else {
        event(slot, len <= 0 ? "relay-eof" : byte == 'E' ? "worker-eof" : "lifetime-error", 0);
        watch(OBSERVER + slot, -1);
    }
}

static int reap(struct pool *p, pid_t child, int status) {
    int slot = 0;
    while (slot < SLOTS && p->pid[slot] != child)
        ++slot;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    event(slot, WIFEXITED(status) ? "exit" : "signal", code);
    if (slot == OTHER)
        return -1; // A descendant adopted by the launcher's subreaper.
    p->pid[slot] = 0;
    watch(OBSERVER + slot, -1);
    p->used[slot] = 0;
    if (slot == UI)
        return code == WEB_LOST || code == NET_LOST ? MONITOR_ERROR : code;
    if (slot == NET)
        return NET_LOST;
    if (!p->active || slot == p->starting)
        return WEB_LOST;
    if (slot == p->retired) {
        p->retired = p->given_up = 0;
        p->retire_by = 0;
    } else if (slot == p->active) {
        // WebKit may release the old page just before sending the commit.
        // Keep this slot reserved until the view confirms the change.
        p->commit_by = now_ms() + 2000;
    }
    return -1;
}

// Evaluate timers in the same loop that reaps the children. A retired
// child cannot be assigned again until waitpid has observed its exit.
static int deadlines(struct pool *p, long long now, int *timeout) {
    if (p->retire_by && now >= p->retire_by) {
        if ((p->retired != WEB && p->retired != NEXT) || p->retired == p->active ||
            p->pid[p->retired] <= 0)
            return MONITOR_ERROR;
        event(p->retired, "retire-timeout", SIGKILL);
        if (kill(p->pid[p->retired], SIGKILL) < 0 && errno != ESRCH)
            return WEB_LOST;
        p->retire_by = 0;
    }
    long long timers[] = {p->retire_by, p->wait_by, p->ready_by, p->commit_by};
    *timeout = -1;
    for (size_t i = 0; i < sizeof timers / sizeof *timers; ++i) {
        if (!timers[i])
            continue;
        if (timers[i] <= now) {
            event(WEB, "timeout", WEB_LOST);
            return WEB_LOST;
        }
        if (*timeout < 0 || timers[i] - now < *timeout)
            *timeout = timers[i] - now;
    }
    return 0;
}

static int supervise_roles(pid_t pids[SLOTS], const volatile sig_atomic_t *stop_requested) {
    struct pool p = {.pid = pids, .waiting = -1};
#ifdef LUMO_NET_OBSERVE
    // Both sandboxes passed their startup gates. pids[NET] is the outer
    // sandbox process. Even "connected" can precede exec of /worker.
    event(NET, "lab-sandbox", pids[NET]);
#endif
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    CHECK(sigprocmask(SIG_BLOCK, &mask, &p.original));
    int signals = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    CHECK(signals);
    watch(SIGNALS, signals);
    while (!*stop_requested) {
        int status, err, timeout = 0;
        pid_t child = waitpid(-1, &status, WNOHANG);
        if (child < 0 && errno == EINTR)
            continue;
        CHECK(child);
        // If the scheduler woke us late, collect an already-exited
        // worker before timing out the request for its slot. Never add
        // an extra grace period to a deadline.
        if (!child && (err = deadlines(&p, now_ms(), &timeout)))
            return err;
#ifdef LUMO_NET_HOPS
        lab_timeout(&timeout);
#endif
        // Drain a queued NET request before interpreting a simultaneous
        // WEB exit. A dead worker must never be mistaken for a live slot.
        int n = poll(fds, NFDS, timeout);
        if (n < 0 && errno == EINTR && !child)
            continue;
        CHECK(n);
#ifdef LUMO_NET_OBSERVE
        if (fds[NET_LOG].revents)
            lab_drain(NET);
        if (fds[UI_LOG].revents)
            lab_drain(UI);
        // Preserve simultaneous readiness before reap can retire a watch.
        // These are supervisor events only, never the WebKit IPC sockets.
        if (fds[NET].revents || fds[OBSERVER + NET].revents || child || fds[SIGNALS].revents)
            dprintf(2, "NETPOLL launch=%lld ms=%lld request=%d watch=%d signals=%d "
                       "commit=%d reaped=%d stage=%d\n",
                    epoch, now_ms() - epoch, fds[NET].revents, fds[OBSERVER + NET].revents,
                    fds[SIGNALS].revents, fds[UI].revents, child, p.used[NET]);
#endif
        if (child) {
            int result = reap(&p, child, status);
            if (result >= 0) {
                if (fds[NET].revents && p.used[NET])
                    return request(&p, NET);
                return result;
            }
        }
        if (fds[SIGNALS].revents) {
            struct signalfd_siginfo info;
            if (read(signals, &info, sizeof info) != sizeof info)
                return MONITOR_ERROR;
            if (info.ssi_signo == SIGTERM)
                break;
        }
        for (int slot = WEB; slot < SLOTS; ++slot)
            if (fds[OBSERVER + slot].revents)
                observe(&p, slot);
        if (fds[NET].revents && (err = request(&p, NET)))
            return err;
        if (fds[READY].revents) {
            char ok;
            if (read(fds[READY].fd, &ok, 1) != 1 || ok != 'R')
                return WEB_LOST;
            watch(READY, -1);
            if ((err = grant(&p, p.starting)))
                return err;
            p.starting = 0;
            p.ready_by = 0;
        }
        // All of them, so that a request is seen after what the view said before it.
        while (poll(&fds[UI], 1, 0) > 0)
            if ((err = commit(&p)))
                return err;
        if ((err = offer(&p, now_ms())))
            return err;
        if (fds[WEB].revents && (err = request(&p, WEB)))
            return err;
    }
    event(UI, "owner-stop", 0);
    return 0;
}
#endif
