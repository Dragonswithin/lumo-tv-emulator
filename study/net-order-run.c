// SPDX-License-Identifier: GPL-2.0-or-later
// One fixed local test in the disposable guest. Use the same libraries
// as NET with neither an interface to the outside nor elevated privileges.
#define _GNU_SOURCE
#include <grp.h>
#include <sched.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/utsname.h>
#include <unistd.h>

int main(int argc, char **argv) {
    struct utsname u;
    if (argc != 2 || (strcmp(argv[1],"cold") && strcmp(argv[1],"warm")) ||
        uname(&u) || strcmp(u.release,"3.10.0") || strcmp(u.machine,"armv7l") ||
        chdir("/data/browser-root/lumo-extras/web/foreground/usr/lib") ||
        unshare(CLONE_NEWNET) || setgroups(0,NULL) || setgid(26191) || setuid(26191) ||
        prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)) return 69;
    char *args[] = {"./ld-linux-armhf.so.3","--library-path","./arm-linux-gnueabihf",
                    "./net-order",argv[1],NULL};
    char *env[] = {"MALLOC_ARENA_MAX=2","GIO_USE_TLS=gnutls","JSC_useJIT=false",NULL};
    execve(args[0],args,env);
    return 70;
}
