// SPDX-License-Identifier: GPL-2.0-or-later
// Outer ARM guest only. The runner owns both markers and the child's lifetime.
#define _GNU_SOURCE
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

enum { MIB = 1 << 20, CHUNK = MIB / 4, FLOOR_KIB = 165 * 1024, MAX_KIB = 850 * 1024 };
static unsigned char block[CHUNK];
static sigset_t stops;

static int marker(const char *path) {
    struct stat st;
    if (lstat(path, &st) == 0)
        return S_ISREG(st.st_mode) && st.st_uid == 0;
    if (errno != ENOENT) err(2, "marker");
    return 0;
}

static unsigned free_kib(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) err(2, "meminfo");
    char line[128];
    unsigned free_pages = 0, swap = 1;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "MemFree: %u", &free_pages) == 1) continue;
        if (sscanf(line, "SwapTotal: %u", &swap) == 1) break;
    }
    fclose(f);
    if (!free_pages || swap) errx(2, "expected MemFree and no swap");
    return free_pages;
}

static int scratch(void) {
    char path[] = "/data/cache-load.XXXXXX";
    // No named data even if the runner ends during creation.
    if (sigprocmask(SIG_BLOCK, &stops, NULL)) err(2, "block");
    int fd = mkstemp(path);
    if (fd < 0 || unlink(path)) err(2, "scratch");
    if (sigprocmask(SIG_UNBLOCK, &stops, NULL)) err(2, "unblock");
    return fd;
}

static void prime(void) {
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) err(2, "mounts");
    char line[1024];
    int ext4 = 0;
    while (fgets(line, sizeof line, f))
        if (strstr(line, " /data ext4 rw,")) ext4 = 1;
    fclose(f);
    if (!ext4) errx(2, "expected writable ext4 /data");
    int fd = scratch();
    if (ftruncate(fd, 800 * MIB)) err(2, "sparse file");
    for (int i = 0; i < 800 * MIB / CHUNK; ++i)
        if (read(fd, block, CHUNK) != CHUNK) errx(2, "short cache read");
    // Keep this inode open, with no mapping or pin preventing reclamation.
    printf("primed_free_kib=%u\n", free_kib());
}

static void dirty(int signal_ready) {
    int fd = scratch();
    for (int offset = 0;; offset = (offset + CHUNK) % (160 * MIB)) {
        if (!offset) ++block[0];
        if (pwrite(fd, block, CHUNK, offset) != CHUNK) errx(2, "short buffered write");
        if (signal_ready) {
            puts("primed");
            if (fflush(stdout)) err(2, "ready");
            signal_ready = 0;
        }
        usleep(20000); // At most 12.5 MiB/s, no catch-up bursts.
    }
}

static void hold_anon(void) {
    int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (fd < 0 || write(fd, "1000", 4) != 4 || close(fd)) err(2, "oom_score_adj");
    while (!marker("/data/cache-lab-now")) usleep(10000);
    unsigned held = 0;
    while (held < MAX_KIB) {
        unsigned avail = free_kib();
        if (avail <= FLOOR_KIB) break;
        unsigned kb = avail - FLOOR_KIB;
        if (kb > 4096) kb = 4096;
        if (kb > MAX_KIB - held) kb = MAX_KIB - held;
        kb -= kb % 4;
        if (!kb) break;
        void *p = mmap(NULL, kb * 1024, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) err(2, "anonymous pages");
        for (unsigned i = 0; i < kb * 1024; i += 4096)
            ((volatile unsigned char *)p)[i] = 1;
        held += kb;
        // Concurrent allocations can race the sample. Give back any overshoot
        // from this step and stop, without chasing later page releases.
        avail = free_kib();
        if (avail <= FLOOR_KIB) {
            unsigned back = FLOOR_KIB - avail;
            if (back > kb) back = kb;
            if (back && munmap(p, back * 1024)) err(2, "release");
            held -= back;
            break;
        }
    }
    printf("anon_kib=%u free_kib=%u\n", held, free_kib());
    fflush(stdout);
}

int main(int argc, char **argv) {
    pid_t parent = getppid();
    struct utsname kernel;
    if (argc != 2 || (strcmp(argv[1], "clean") && strcmp(argv[1], "dirty") &&
                      strcmp(argv[1], "late") && strcmp(argv[1], "anon")) ||
        parent <= 1 || getuid() || geteuid() || uname(&kernel) ||
        strcmp(kernel.machine, "armv7l") || strcmp(kernel.release, "3.10.0") ||
        sysconf(_SC_PAGESIZE) != 4096 || !marker("/data/cache-lab-enabled"))
        errx(2, "disposable ARM guest only");
    sigemptyset(&stops);
    sigaddset(&stops, SIGTERM);
    sigaddset(&stops, SIGALRM);
    if (signal(SIGTERM, SIG_DFL) == SIG_ERR || signal(SIGALRM, SIG_DFL) == SIG_ERR ||
        sigprocmask(SIG_UNBLOCK, &stops, NULL) || prctl(PR_SET_PDEATHSIG, SIGTERM) ||
        parent != getppid())
        return 2;
    alarm(160);
    umask(0077);
    free_kib();
    int anon = !strcmp(argv[1], "anon");
    if (!anon) prime();
    if (!strcmp(argv[1], "dirty")) dirty(1);
    puts("primed");
    if (fflush(stdout)) err(2, "ready");
    if (anon) hold_anon();
    if (!strcmp(argv[1], "late")) {
        // Give the toolbar time to establish its first Wayland buffer.
        // Check Dirty and Writeback during the measured page separately.
        sleep(9);
        dirty(0);
    }
    for (;;) pause();
}
