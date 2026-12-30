// Offline, private ARM guest probe. Uses the verified Lumo controller, including
// its single-visit lock and all sandbox checks. No web engine flags are set.
#define _GNU_SOURCE
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define OK(x) do { if ((x) < 0) err(2, "%s", #x); } while (0)
#define MOUNT "/data/web-metrics"
static int keys = -1, pictures = -1;
static pid_t session;
static uint32_t *page;
static int64_t ms(void) {
    struct timespec t;
    OK(clock_gettime(CLOCK_MONOTONIC, &t));
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void stop(void) {
    if (session <= 0) return;
    if (keys >= 0) close(keys);
    if (pictures >= 0) close(pictures);
    int st;
    for (int i = 0; i < 60; i++) {
        if (waitpid(session, &st, WNOHANG) == session) {
            printf("viewer_status %d\n", st);
            return;
        }
        if (i == 30) kill(session, SIGTERM);
        usleep(100000);
    }
    kill(session, SIGKILL);
    waitpid(session, &st, 0);
}

static void put(const char *file, long value) {
    int fd = open(file, O_WRONLY | O_CLOEXEC);
    OK(fd); OK(dprintf(fd, "%ld", value)); OK(close(fd));
}

static long number(const char *file) {
    FILE *f = fopen(file, "r");
    if (!f) err(2, "%s", file);
    long value;
    if (fscanf(f, "%ld", &value) != 1) errx(2, "missing %s", file);
    fclose(f);
    return value;
}

// Account only the manager and its descendants. Ignore the receiver.
static unsigned sample(int documents) {
    FILE *pids = fopen("cgroup.procs", "r");
    if (!pids) err(2, "cgroup.procs");
    int pid, count = 0;
    unsigned pss = 0, swap = 0, users = 0, filtered = 0, bad = 0;
    while (fscanf(pids, "%d", &pid) == 1) {
        char name[80], line[256];
        snprintf(name, sizeof name, "/proc/%d/status", pid);
        FILE *f = fopen(name, "r");
        if (!f) continue;
        unsigned uid=0, mode=0;
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "Uid:", 4)) sscanf(line, "Uid: %u", &uid);
            if (!strncmp(line, "Seccomp:", 8)) sscanf(line, "Seccomp: %u", &mode);
        }
        if (uid >= 26183 && uid <= 26185) {
            users |= 1u << (uid - 26183);
            if (mode == 2) filtered |= 1u << (uid - 26183);
            else bad++;
        }
        fclose(f);
        snprintf(name, sizeof name, "/proc/%d/smaps", pid);
        f = fopen(name, "r");
        if (!f) err(2, "smaps");
        count++;
        while (fgets(line, sizeof line, f)) {
            unsigned k;
            if (sscanf(line, "Pss: %u", &k) == 1) pss += k;
            if (sscanf(line, "Swap: %u", &k) == 1) swap += k;
        }
        fclose(f);
    }
    fclose(pids);
    printf("documents=%d processes=%d PSS_KiB=%u swap_KiB=%u cgroup_KiB=%ld peak_KiB=%ld "
           "limit_hits=%ld sandbox_UID_mask=%u filtered=%u missing=%u\n", documents, count, pss, swap,
           number("memory.usage_in_bytes") / 1024, number("memory.max_usage_in_bytes") / 1024,
           number("memory.failcnt"), users, filtered, bad);
    if (swap || !pss) errx(2, "unexpected swap or missing memory readings");
    if (page && (filtered != 7 || bad)) errx(2, "missing role filter");
    return users;
}

static void receive(void *out, size_t n, int64_t deadline) {
    while (n) {
        struct pollfd p = {pictures, POLLIN, 0};
        int left = (int)(deadline - ms());
        if (left <= 0 || poll(&p, 1, left) <= 0) errx(3, "viewer timed out");
        ssize_t got = read(pictures, out, n);
        if (got <= 0) errx(3, "no complete viewer frame");
        out = (char *)out + got;
        n -= got;
    }
}

#ifndef BROWSER_HELPERS_ONLY
// Check many distinct pixels for each requested local document in the same
// received 1080p painting. Optionally forward just the verified last frame.
static unsigned image(int64_t deadline) {
    uint32_t part[1920];
    char header[4];
    receive(header, sizeof header, deadline);
    if (memcmp(header, "LWE1", 4)) errx(3, "expected a whole 1080p frame");
    unsigned a = 0, b = 0, c = 0;
    for (int row = 0; row < 1080; row++) {
        receive(part, sizeof part, deadline);
        if (page) memcpy(page + 1920*row, part, sizeof part);
        for (int i = 0; i < 1920; i += 16) {
            unsigned pixel = part[i] & 0xffffff;
            a += pixel == 0x224466;
            b += pixel == 0x469098;
            c += pixel == 0x945940;
        }
    }
    return (a > 500) + 2 * (b > 500) + 4 * (c > 500);
}

int main(int argc, char **argv) {
    int stream = argc == 3 && !strcmp(argv[2], "--lwe");
    long mb = argc == 2 || stream ? atol(argv[1]) : 0;
    if ((mb != 610 && mb != 810) || geteuid() || access("/data/desk-web", X_OK) ||
        access("/data/lumo-extras/web-apps/desk/assets/agenda.html", R_OK)) return 1;
    FILE *output = NULL;
    if (stream) {
        int fd = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
        OK(fd);
        output = fdopen(fd, "wb");
        if (!output) err(2, "frame stream");
        OK(dup2(STDERR_FILENO, STDOUT_FILENO));
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    OK(unshare(CLONE_NEWNS | CLONE_NEWNET));
    OK(mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL));
    OK(mount("none", MOUNT, "cgroup", MS_NOSUID | MS_NODEV | MS_NOEXEC, "memory"));
    OK(chdir(MOUNT));
    char group[40];
    snprintf(group, sizeof group, "web-%d", getpid());
    OK(mkdir(group, 0755));
    OK(chdir(group));
    put("memory.limit_in_bytes", mb * 1048576);
    int in[2], out[2];
    OK(pipe2(in, O_CLOEXEC)); OK(pipe2(out, O_CLOEXEC));
    signal(SIGPIPE, SIG_IGN);
    atexit(stop);
    int64_t started = ms();
    session = fork(); OK(session);
    if (session == 0) {
        put("tasks", 0);
        OK(chdir("/"));
        OK(dup2(in[0], STDIN_FILENO)); OK(dup2(out[1], STDOUT_FILENO));
        char *args[] = {"/data/desk-web", "open", "desk", NULL};
        char *env[] = {NULL};
        execve(args[0], args, env);
        err(2, "controller");
    }
    close(in[0]); close(out[1]);
    keys = in[1]; pictures = out[0];
    if (stream && !(page = malloc(1920*1080*4))) err(2, "frame");
    unsigned mask;
    do {
        mask = image(started + 60000);
        printf("first_document_ms=%lld markers=%u\n", (long long)(ms() - started), mask);
    } while (mask != 1);
    sleep(1);
    unsigned first = sample(1);
    int64_t input = ms();
    OK(write(keys, "R", 1));
    do {
        mask = image(input + 15000);
        printf("after_right_ms=%lld markers=%u\n", (long long)(ms() - input), mask);
    } while (mask != 7);
    sleep(1);
    unsigned all = sample(3);
    if (first != 7 || all != 7) errx(3, "could not verify the three WPE roles");
    if (stream) {
        if (fwrite("LWE1", 1, 4, output) != 4 ||
            fwrite(page, 4, 1920*1080, output) != 1920*1080 || fclose(output))
            err(3, "sending frame");
        free(page);
    }
    return 0;
}

#endif
