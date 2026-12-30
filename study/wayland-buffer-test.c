// SPDX-License-Identifier: GPL-2.0-or-later
// Lab only. Load into the test toolbar alone for a single --start check.
// Fail its first full-size named Wayland buffer on Linux 3.10.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int ftruncate(int fd, off_t bytes) {
    static atomic_flag failed = ATOMIC_FLAG_INIT;
    static const char prefix[] = "/run/user/wayland-shm-";
    int (*resize)(int, off_t) = dlsym(RTLD_NEXT, "ftruncate");
    if (!resize) _exit(2);
    if (bytes >= 1024 * 1024 && getenv("LUMO_BROWSER_TEST")) {
        char link[48], path[128];
        snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
        if (readlink(link, path, sizeof path) >= (ssize_t)sizeof prefix - 1 &&
            !memcmp(path, prefix, sizeof prefix - 1) && !atomic_flag_test_and_set(&failed)) {
            dprintf(2, "window-fixture=ENOSPC bytes=%lld\n", (long long)bytes);
            errno = ENOSPC;
            return -1;
        }
    }
    return resize(fd, bytes);
}
