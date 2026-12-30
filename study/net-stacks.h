// SPDX-License-Identifier: GPL-2.0-or-later
// Only the offline ARM NET test entry includes this file. No external
// PID, address or path input. Never export raw stack memory, packet data,
// arguments other than futex location/operation, or names from user files.
#pragma once
_Static_assert(sizeof(void *) == 4, "ARMv7 study only");
enum { RX_MAX = 192, WORDS = 4096, CANDIDATES = 48 };
struct text_area {
    unsigned begin, end, fileoff;
    char image[96];
    int emitted;
};
static struct text_area code[RX_MAX];
static unsigned modules;
struct point {
    int nr;
    unsigned location, op, sp, pc;
};

static int point(int tid, struct point *out) {
    char line[224];
    int err = metadata(tid, "syscall", line, sizeof line);
    if (err) return err;
    if (!strncmp(line, "running", 7)) return -EAGAIN;
    if (sscanf(line, "%d %x %x %*x %*x %*x %*x %x %x", &out->nr, &out->location,
               &out->op, &out->sp, &out->pc) != 5) return -ENODATA;
    if (out->nr != SYS_futex) out->location = out->op = 0;
    return 0;
}

// A thread's current SP must lie in its own writable anonymous stack.
// Only retain the executable file mappings used by potential return PCs.
static int regions(const struct point *at, unsigned *top) {
    FILE *map = fopen("/proc/self/maps", "re");
    if (!map) return -errno;
    char line[512];
    *top = 0;
    modules = 0;
    while (fgets(line, sizeof line, map)) {
        unsigned lo, hi, off;
        char mode[5];
        int p = 0;
        if (sscanf(line, "%x-%x %4s %x %*x:%*x %*s %n", &lo, &hi, mode, &off, &p) != 4 ||
            p <= 0 || hi <= lo) continue;
        char *path = line + p;
        path[strcspn(path, "\n")] = 0;
        if (at->sp >= lo && at->sp < hi && !strcmp(mode, "rw-p") && !off &&
            (!*path || !strncmp(path, "[stack", 6)))
            *top = hi;
        if (mode[2] != 'x' || modules >= RX_MAX ||
            (strncmp(path, "/usr/lib/", 9) && strncmp(path, "/lib/", 5) && strcmp(path, "/worker")))
            continue;
        const char *name = strrchr(path, '/') + 1;
        size_t n = strlen(name);
        if (!n || n >= sizeof code[0].image ||
            strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.+") != n)
            continue;
        struct text_area *m = &code[modules++];
        *m = (struct text_area){.begin = lo, .end = hi, .fileoff = off};
        memcpy(m->image, name, n + 1);
    }
    fclose(map);
    return *top ? 0 : -ERANGE;
}

static int executable(unsigned pc) {
    pc &= ~1u;
    for (unsigned i = 0; i < modules; ++i) {
        struct text_area *m = &code[i];
        if (pc < m->begin || pc >= m->end) continue;
        if (!m->emitted) {
            char line[200];
            int n = snprintf(line, sizeof line, "KMAP %x %x %x %s\n",
                             m->begin, m->end, m->fileoff, m->image);
            if (n > 0 && (unsigned)n < sizeof line)
                (void)send(2, line, n, MSG_DONTWAIT | MSG_NOSIGNAL);
            m->emitted = 1;
        }
        return 1;
    }
    return 0;
}

static int stack_view(int tid) {
    struct point at = {0}, again = {0};
    int err = point(tid, &at);
    if (err) return err;
    unsigned top;
    err = regions(&at, &top);
    report(6, tid, at.nr, at.location, at.op, at.sp, at.pc, top, err);
    if (err || (at.sp & 3)) return err ? err : -EINVAL;
    int mem = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    if (mem < 0) return -errno;
    // Bounded to the contiguous region containing the SP returned by
    // this same thread's kernel record. Discard if it moved during read.
    unsigned words[WORDS], n = top - at.sp;
    if (n > sizeof words) n = sizeof words;
    ssize_t got = pread(mem, words, n, (off_t)at.sp);
    int saved = errno;
    close(mem);
    if (got < 0) return -saved;
    if (point(tid, &again) || memcmp(&at, &again, sizeof at)) return -EAGAIN;
    executable(at.pc);
    unsigned used = 0;
    int batch[6] = {0};
    for (unsigned i = 0; i < (unsigned)got / sizeof *words && used < CANDIDATES; ++i) {
        if (!executable(words[i])) continue;
        batch[2 * (used % 3)] = 4 * i;
        batch[2 * (used % 3) + 1] = (int)words[i];
        if (++used % 3 == 0) {
            report(7, tid, 3, batch[0], batch[1], batch[2], batch[3], batch[4], batch[5]);
            memset(batch, 0, sizeof batch);
        }
    }
    if (used % 3)
        report(7, tid, used % 3, batch[0], batch[1], batch[2], batch[3], batch[4], batch[5]);
    return (int)used;
}

static void net_stacks(void) {
    if (mark != 1 || getuid() != 26191 || getpid() != 2) return;
    DIR *dir = opendir("/proc/self/task");
    if (!dir) {
        report(8, 0, -errno, 0, 0, 0, 0, 0, 0);
        return;
    }
    int sampler = syscall(SYS_gettid);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        int tid = atoi(entry->d_name);
        if (!tid || tid == sampler) continue;
        int count = stack_view(tid);
        report(8, tid, count, 0, 0, 0, 0, 0, 0);
    }
    closedir(dir);
}
