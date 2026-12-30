// SPDX-License-Identifier: GPL-2.0-or-later
// Deterministic state checks. No processes, mounts, signals or wall waits.
// Compile with the same pinned ipc.h as the study launcher.
#include "ipc.h"
#include <assert.h>

static int kills;
static int record_signal(pid_t target, int sig) {
    assert(target == 41 && sig == SIGKILL);
    ++kills;
    return 0;
}

#define kill record_signal
#include "launcher-watch.h"
#undef kill

static int sandbox(int role, int listener, int signal_fd, pid_t parent) {
    abort();
}

static int publish(struct pool *p, int peer, char state) {
    assert(send(peer, &state, 1, MSG_NOSIGNAL) == 1);
    return commit(p);
}

int main(void) {
    epoch = now_ms();
    for (int i = 0; i < NFDS; ++i)
        fds[i].fd = -1;
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, pair));
    watch(UI, pair[0]);
    pid_t children[SLOTS] = {[WEB] = 41};
    struct pool p = {.pid = children, .waiting = -1};
    int relay[2];
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, relay));
    p.waiting = relay[0];
    assert(!offer(&p, epoch) && p.active == WEB && p.waiting < 0);
    char grant;
    assert(read(relay[1], &grant, 1) == 1 && grant == 'Y');
    close(relay[1]);
    assert(publish(&p, pair[1], 'S') == WEB_LOST); // No candidate.
    children[NEXT] = 42;
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, relay));
    p.waiting = relay[0];
    // A provisional page may ask for a WEB before any commit at all.
    assert(!offer(&p, epoch) && p.active == WEB && p.waiting < 0);
    assert(read(relay[1], &grant, 1) == 1 && grant == 'Z');
    close(relay[1]);
    assert(publish(&p, pair[1], 'C') == 0); // A spare is not a swap.
    assert(p.active == WEB && !p.retired);
    assert(publish(&p, pair[1], 'S') == 0);
    assert(p.active == NEXT && p.retired == WEB);
    assert(publish(&p, pair[1], 'S') == WEB_LOST); // Never reuse a retiring slot.
    const long long end = p.retire_by;
    int spare = dup(pair[1]);
    assert(spare >= 0);
    assert(!request_web(&p, spare, end - 2000));
    assert(p.waiting == spare && p.wait_by == end + 2000);
    int timeout;
    assert(!deadlines(&p, end - 1, &timeout) && timeout == 1 && !kills);
    assert(!deadlines(&p, end, &timeout) && timeout == 2000 && kills == 1);
    assert(!offer(&p, end) && p.waiting == spare && p.wait_by == end + 2000);
    // A separate stalled request must fail at 4 s if nobody exits.
    struct pool stalled = p;
    assert(!deadlines(&stalled, end + 1999, &timeout) && timeout == 1);
    assert(deadlines(&stalled, end + 2000, &timeout) == WEB_LOST && kills == 1);
    // Reap at commit + 2300 ms, then use a ready fake worker.
    assert(!deadlines(&p, end + 300, &timeout) && timeout == 1700);
    assert(reap(&p, 41, SIGKILL) < 0 && p.retired == 0 && children[WEB] == 0);
    assert(children[NEXT] == 42 && p.active == NEXT);

    children[WEB] = 43;
    assert(!offer(&p, end + 300) && !p.wait_by && p.waiting < 0);
    assert(read(pair[0], &grant, 1) == 1 && grant == 'Y');
    assert(!deadlines(&p, end + 300, &timeout) && timeout == -1);
    // The former process can exit immediately before the commit arrives.
    assert(reap(&p, 42, 0) < 0 && p.active == NEXT && p.commit_by);
    assert(!publish(&p, pair[1], 'S') && p.active == WEB && !p.retired && !p.commit_by);
    assert(!deadlines(&p, now_ms(), &timeout) && timeout == -1 && kills == 1);

    // A slow page in one slot, the page before it in the other. The spare that
    // WebKit wants meanwhile waits without a limit, and gets the slot of the
    // former page after the commit.
    long long now = now_ms();
    children[NEXT] = 41;
    p.used[NEXT] = p.used[WEB] = 2;
    assert(!publish(&p, pair[1], 'N') && !publish(&p, pair[1], 'L'));
    assert((spare = dup(pair[1])) >= 0 && !request_web(&p, spare, now));
    assert(!deadlines(&p, now + 600000, &timeout) && timeout == -1 && !p.retired);
    struct pool slow = p;
    assert(!publish(&slow, pair[1], 'S') && slow.active == NEXT && slow.retired == WEB);
    assert(!offer(&slow, now) && slow.wait_by == now + 4000 && slow.waiting == spare);
    // Somebody goes on to another address instead. WebKit takes the waiting spare.
    struct pool other = p;
    assert(!publish(&other, pair[1], 'N') && !offer(&other, now));
    assert(other.retired == NEXT && other.retire_by == now + 500 && other.wait_by == now + 4000);
    assert(!deadlines(&other, now + 499, &timeout) && timeout == 1 && kills == 1);
    // If it arrives in this time, it is the page. The one before it goes.
    struct pool late = other;
    assert(!publish(&late, pair[1], 'S') && late.active == NEXT && late.retired == WEB);
    assert(!deadlines(&other, now + 500, &timeout) && kills == 2);
    assert(reap(&other, 41, SIGKILL) < 0 && !other.retired && other.active == WEB);
    children[NEXT] = 41;
    // A page that never arrived has kept its process. The next address needs one.
    close(p.waiting);
    p.waiting = -1;
    assert(!publish(&p, pair[1], 'N') && (spare = dup(pair[1])) >= 0);
    assert(!request_web(&p, spare, now) && p.needed && p.retired == NEXT);
    watch(OBSERVER + WEB, -1);
    close(pair[0]);
    close(pair[1]);
    puts("WEB passed: wait at 0, kill at 2000, reap at 2300, stuck request times out at 4000 ms");
    puts("A page given up goes after 500 ms. A spare beside a slow page waits as long as that takes.");
}
