// SPDX-License-Identifier: GPL-2.0-or-later
// One fresh --start in the private ARM guest. Sample only our two tab
// groups. No IPC descriptors, page data, command lines or system-wide scan.
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WEB "/data/browser-root/lumo-extras/web"
enum { PERIOD = 50, NET_UID = 26191 };
static struct stat launch, worker;

static long long now(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
        abort();
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static int metadata(int dir, const char *name, char *buf, size_t size) {
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, size - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    return 1;
}

// Session holds its hidden v1 memory and freezer directories. Only
// follow a directory handle to the memory controller's browser subtree.
static int groups(pid_t broker) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/fd", broker);
    DIR *fds = opendir(path);
    if (!fds)
        return -1;
    int result = -1;
    struct dirent *d;
    while (result < 0 && (d = readdir(fds))) {
        if (*d->d_name == '.')
            continue;
        // fstatfs on an O_PATH descriptor needs a newer kernel than 3.10.
        struct stat entry;
        if (fstatat(dirfd(fds), d->d_name, &entry, 0) || !S_ISDIR(entry.st_mode))
            continue;
        int root = openat(dirfd(fds), d->d_name, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        if (root < 0)
            continue;
        struct statfs fs;
        struct stat limit;
        if (!fstatfs(root, &fs) && fs.f_type == CGROUP_SUPER_MAGIC &&
            !fstatat(root, "memory.limit_in_bytes", &limit, 0))
            result = openat(root, "browser", O_DIRECTORY | O_PATH | O_CLOEXEC | O_NOFOLLOW);
        close(root);
    }
    closedir(fds);
    return result;
}

static int process(int pid) {
    char path[48];
    snprintf(path, sizeof path, "/proc/%d", pid);
    return open(path, O_DIRECTORY | O_PATH | O_CLOEXEC | O_NOFOLLOW);
}

static int same(int proc, const char *name, const struct stat *expected) {
    struct stat s;
    return !fstatat(proc, name, &s, 0) && s.st_ino == expected->st_ino &&
           s.st_dev == expected->st_dev;
}

static int parent(int proc, int net) {
    char buf[1024];
    if (!metadata(proc, "status", buf, sizeof buf))
        return -1;
    char *ppid = strstr(buf, "\nPPid:");
    char *uid = strstr(buf, "\nUid:");
    if (!ppid || (net && (!uid || atoi(uid + 5) != NET_UID)))
        return -1;
    return atoi(ppid + 6);
}

// Bubblewrap has a monitor and a private init between launch and NET.
// Check the whole ancestry to the still-unreaped broker we forked.
static int supervisor(int proc, int broker) {
    int pid = parent(proc, 1);
    for (int i = 0; i < 6 && pid > 1 && pid != broker; ++i) {
        int dir = process(pid);
        if (dir < 0)
            break;
        int next = parent(dir, 0);
        int match = next == broker && same(dir, "exe", &launch);
        close(dir);
        if (match)
            return pid;
        pid = next;
    }
    return -1;
}

struct task {
    int proc, pid, owner, samples, executed;
};

static void discover(struct task *t, int group, int tab, int broker) {
    char path[48], list[1024];
    snprintf(path, sizeof path, "tab%d/cgroup.procs", tab);
    if (!metadata(group, path, list, sizeof list))
        return;
    for (char *s = strtok(list, "\n"); s; s = strtok(NULL, "\n")) {
        int pid = atoi(s);
        int dir = process(pid);
        if (dir < 0)
            continue;
        int owner = supervisor(dir, broker);
        if (owner > 0 && same(dir, "root/init", &launch) && same(dir, "root/worker", &worker)) {
            t->proc = dir;
            t->pid = pid;
            t->owner = owner;
            return;
        }
        close(dir);
    }
}

static int sample(struct task *t, int tab) {
    char buf[2048];
    int net = same(t->proc, "exe", &worker);
    if ((!net && !same(t->proc, "exe", &launch)) ||
        !metadata(t->proc, "stat", buf, sizeof buf))
        return 0;
    char *end = strrchr(buf, ')');
    char state;
    unsigned long long user, system;
    int threads;
    // stat fields 3, 14, 15, 20. Skip comm, which may include spaces.
    if (!end || sscanf(end + 1, " %c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s"
                                 " %llu %llu %*s %*s %*s %*s %d",
                       &state, &user, &system, &threads) != 4)
        return 0;
    // stat ticks cover the process. schedstat covers its leader only.
    // Disabled kernels can omit schedstat or supply zero counters.
    long long run = -1, wait = -1, slices = -1;
    if (metadata(t->proc, "schedstat", buf, sizeof buf) &&
        sscanf(buf, "%lld %lld %lld", &run, &wait, &slices) != 3)
        run = wait = slices = -1;
    // This build of 3.10 omits schedstat. Also record the leader's
    // context switches. Even very short wakes can increment these.
    long long switches = -1;
    if (metadata(t->proc, "status", buf, sizeof buf)) {
        char *v = strstr(buf, "\nvoluntary_ctxt_switches:");
        char *n = strstr(buf, "\nnonvoluntary_ctxt_switches:");
        if (v && n)
            switches = atoll(strchr(v, ':') + 1) + atoll(strchr(n, ':') + 1);
    }
    printf("NETTASK at=%lld tab=%d supervisor=%d pid=%d exec=%d state=%c threads=%d "
           "user=%llu system=%llu run_ns=%lld wait_ns=%lld slices=%lld switches=%lld\n",
           now(), tab, t->owner, t->pid, net, state, threads, user, system, run, wait, slices,
           switches);
    ++t->samples;
    t->executed |= net;
    return 1;
}

int main(int argc, char **argv) {
    (void)argv;
    struct utsname u;
    if (argc != 1 || getuid() || geteuid() || uname(&u) || strcmp(u.release, "3.10.0") ||
        strcmp(u.machine, "armv7l") || stat(WEB "/launch", &launch) ||
        stat(WEB "/child-bin/WPENetworkProcess", &worker))
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    long long start = now();
    pid_t broker = fork();
    if (broker < 0)
        return 2;
    if (!broker) {
        if (dup2(1, 2) < 0)
            _exit(126);
        execl("/data/browse", "browse", "/data/browser-root", "/data/desktop", "--start",
              (char *)NULL);
        _exit(127);
    }
    printf("NETBEGIN at=%lld broker=%d period_ms=%d hz=%ld\n", start, broker, PERIOD,
           sysconf(_SC_CLK_TCK));
    int group = -1, status;
    struct task tasks[2] = {{.proc = -1}, {.proc = -1}};
    long long worst = 0, previous = start;
    for (;;) {
        struct timespec delay = {.tv_nsec = PERIOD * 1000000L};
        long long before = now();
        while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {}
        long long at = now(), late = at - before - PERIOD;
        if (late > worst)
            worst = late;
        // Delay in this observer is a guest scheduling indicator only.
        // Report the cost of the previous sampling pass separately.
        if (late >= 5 || before - previous >= 5)
            printf("NETGAP at=%lld late_ms=%lld work_ms=%lld\n", at, late, before - previous);
        previous = at;
        pid_t done = waitpid(broker, &status, WNOHANG);
        if (done == broker)
            break;
        if (done < 0 && errno != EINTR)
            return 2;
        if (group < 0)
            group = groups(broker);
        for (int i = 0; group >= 0 && i < 2; ++i) {
            struct task *t = &tasks[i];
            if (t->proc < 0)
                discover(t, group, i, broker);
            if (t->proc >= 0 && !sample(t, i)) {
                printf("NETGONE at=%lld tab=%d supervisor=%d pid=%d\n", now(), i, t->owner, t->pid);
                close(t->proc);
                t->proc = -1;
            }
        }
    }
    for (int i = 0; i < 2; ++i)
        if (tasks[i].proc >= 0)
            close(tasks[i].proc);
    if (group >= 0)
        close(group);
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    printf("NETEND at=%lld code=%d worst_late_ms=%lld samples0=%d samples1=%d exec0=%d exec1=%d\n",
           now(), code, worst, tasks[0].samples, tasks[1].samples, tasks[0].executed,
           tasks[1].executed);
    return code ? code : tasks[0].executed && tasks[1].executed ? 0 : 3;
}
