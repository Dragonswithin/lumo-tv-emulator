// SPDX-License-Identifier: GPL-2.0-or-later
// LD_PRELOAD for selected desktop clients in cage.c only. That launcher owns
// /run and creates the private directory below before dropping privileges.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#define RUNTIME "/run/user"
#define TMPFS_MAGIC 0x01021994

int memfd_create(const char *name, unsigned flags)
{
    int fd = syscall(SYS_memfd_create, name, flags);
    if (fd >= 0 || errno != ENOSYS) return fd;

    if (!name) { errno = EFAULT; return -1; }
    // ALLOW_SEALING lets the client try. Leave fcntl to the kernel.
    // Linux 3.10 cannot enforce seals, so clients requiring them must fail.
    if (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING) || strnlen(name, 250) == 250) {
        errno = EINVAL;
        return -1;
    }
    struct stat st;
    struct statfs fs;
    if (lstat(RUNTIME, &st) || statfs(RUNTIME, &fs)) return -1;
    if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 07777) != 0700 || fs.f_type != TMPFS_MAGIC) {
        errno = EACCES;
        return -1;
    }

    char path[] = RUNTIME "/buffer-XXXXXX";
    fd = mkostemp(path, flags & MFD_CLOEXEC ? O_CLOEXEC : 0);
    if (fd < 0) return -1;
    if (unlink(path)) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}
