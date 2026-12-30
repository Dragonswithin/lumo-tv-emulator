// SPDX-License-Identifier: GPL-2.0-or-later
// Disposable ARM guest only. Force the two real calls into their measured
// order. Stop imposing any wait before checking either kernel wait state.
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#define LUMO_ORDER_TEST
#include "net-main.c"
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static atomic_int worker_tid, arrived, released, done;
static int leader;

static int threads(void) {
    DIR *dir = opendir("/proc/self/task");
    if (!dir) _exit(71);
    int count = 0;
    struct dirent *e;
    while ((e = readdir(dir))) if (atoi(e->d_name)) ++count;
    closedir(dir);
    return count;
}

struct usage { int rss, dirty; };
static struct usage usage(void) {
    FILE *f = fopen("/proc/self/smaps", "re");
    if (!f) _exit(72);
    char buf[256];
    struct usage v = {0};
    while (fgets(buf, sizeof buf, f)) {
        int n;
        if (sscanf(buf, "Rss: %d", &n) == 1) v.rss += n;
        if (sscanf(buf, "Private_Dirty: %d", &n) == 1) v.dirty += n;
    }
    fclose(f);
    if (!v.rss) _exit(73);
    return v;
}

static long long micros(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) _exit(74);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

static void wait_until(atomic_int *flag) {
    long long end = micros() + 2000000;
    while (!atomic_load(flag)) {
        if (micros() > end) _exit(75);
        usleep(500);
    }
}

static void (*add_interface)(GType, GType, const GInterfaceInfo *);
static GType (*address_type)(void);

// The worker has already entered GIO's real once section. Let libsoup
// reach its local-address property before proceeding into GObject.
void g_type_add_interface_static(GType type, GType iface, const GInterfaceInfo *info) {
    if (worker_tid && syscall(SYS_gettid) == worker_tid &&
        !strcmp(g_type_name(type), "GInetSocketAddress")) {
        arrived = 1;
        wait_until(&released);
        released = 2;
    }
    if (!add_interface) _exit(76);
    add_interface(type, iface, info);
}

GType g_inet_socket_address_get_type(void) {
    if (arrived && syscall(SYS_gettid) == leader) released = 1;
    if (!address_type) _exit(76);
    return address_type();
}

static void *gio(void *unused) {
    worker_tid = syscall(SYS_gettid);
    g_type_ensure(G_TYPE_PROXY_ADDRESS);
    done = 1;
    arrived = 1;
    return NULL;
}

static unsigned waiting(int tid) {
    char path[96];
    snprintf(path, sizeof path, "/proc/self/task/%d/wchan", tid);
    FILE *fp = fopen(path, "re");
    if (!fp) { perror("task state"); _exit(90); }
    char line[80];
    if (!fgets(line, sizeof line, fp)) { perror("read wait channel"); _exit(91); }
    fclose(fp);
    line[strcspn(line, "\n")] = 0;
    if (strcmp(line, "futex_wait_queue_me") && strcmp(line, "futex_wait")) {
        printf("leader=%d unexpected wait channel %.48s\n", tid == leader, line);
        _exit(92);
    }
    // On this 3.10 ARM guest the unfiltered test can report syscall 0.
    // Cross-check the wait channel with the private-wait arguments.
    snprintf(path, sizeof path, "/proc/self/task/%d/syscall", tid);
    fp = fopen(path, "re");
    unsigned addr, op;
    if (!fp || fscanf(fp, "%*d %x %x", &addr, &op) != 2 || !addr || op != 128) _exit(93);
    fclose(fp);
    return addr;
}

static void *witness(void *unused) {
    wait_until(&released);
    usleep(100000);
    if (released != 2 || done) _exit(78);
    unsigned a = waiting(leader), b = waiting(worker_tid);
    usleep(200000);
    if (done || a == b || waiting(leader) != a || waiting(worker_tid) != b) _exit(78);
    puts("ORDER cold=blocked released=1 futexes=2");
    _exit(0);
}

int main(int argc, char **argv) {
    if (argc != 2 || getuid() != 26191 || threads() != 1) return 80;
    int warm = !strcmp(argv[1], "warm");
    if (!warm && strcmp(argv[1], "cold")) return 81;
    alarm(5);
    setvbuf(stdout, NULL, _IONBF, 0);
    leader = syscall(SYS_gettid);
    add_interface = dlsym(RTLD_NEXT, "g_type_add_interface_static");
    address_type = dlsym(RTLD_NEXT, "g_inet_socket_address_get_type");
    if (!add_interface || !address_type) return 82;
    if (warm) {
        struct usage before = usage();
        long long t = micros();
        if (!prepare_classes()) return 83;
        long long elapsed = micros() - t;
        struct usage after = usage();
        if (threads() != 1) return 84;
        printf("COST threads=1 us=%lld rss_kib=%d private_dirty_kib=%d\n", elapsed,
               after.rss - before.rss, after.dirty - before.dirty);
    }
    pthread_t task, watcher;
    if (pthread_create(&task, NULL, gio, NULL)) return 85;
    wait_until(&arrived);
    if (!warm && pthread_create(&watcher, NULL, witness, NULL)) return 86;
    if (!g_type_class_ref(SOUP_TYPE_SESSION)) return 87;
    if (pthread_join(task, NULL) || !done || !warm) return 88;
    puts("ORDER warm=ready");
    return 0;
}
