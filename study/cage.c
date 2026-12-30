#define _GNU_SOURCE
#include <err.h>
#include <linux/loop.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <time.h>
#include <fcntl.h>
#include <grp.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#define OK(x) do {if((x)<0)err(2,"%s",#x);}while(0)
#ifdef DESKTOP
#define UID 7349
#define PERSON "Home"
#else
#define UID 1001
#define PERSON "test"
#endif
static void dev(char *path, int major, int minor){
    OK(mknod(path,S_IFCHR|0666,makedev(major,minor)));
}
static void put(char *path, long value){
    int fd=open(path,O_WRONLY);
    OK(fd); OK(dprintf(fd,"%ld",value)); OK(close(fd));
}
// For the single compressed-root trial. No modules or physical block devices.
static void packed(void) {
    struct timespec start;
    OK(clock_gettime(CLOCK_MONOTONIC,&start));
    dprintf(1,"before_mount %.3f\n",start.tv_sec+start.tv_nsec*1e-9);
    int fd=open("/data/ice.sqfs",O_RDONLY|O_CLOEXEC);
    OK(fd);
    const char *device="/dev/block/loop1";
    int loop=open(device,O_RDONLY|O_CLOEXEC); OK(loop);
    OK(ioctl(loop,LOOP_SET_FD,fd));
    struct loop_info64 info={.lo_flags=LO_FLAGS_AUTOCLEAR|LO_FLAGS_READ_ONLY};
    if(ioctl(loop,LOOP_SET_STATUS64,&info)<0){
        ioctl(loop,LOOP_CLR_FD,0); err(2,"loop status");
    }
    mkdir("/data/study-root",0755);
    OK(mount(device,"/data/study-root","squashfs",MS_RDONLY|MS_NOSUID|MS_NODEV,NULL));
    close(loop); close(fd);
    OK(chdir("/data/study-root"));
    OK(mount("/data/desktop/usr/local/bin","usr/local/bin",NULL,MS_BIND,NULL));
    OK(mount("/data/desktop/etc/passwd","etc/passwd",NULL,MS_BIND,NULL));
    OK(mount("/data/desktop/etc/group","etc/group",NULL,MS_BIND,NULL));
    OK(mount("/data/desktop/var/lib/dbus","var/lib/dbus",NULL,MS_BIND,NULL));
    OK(mount("tmpfs","home","tmpfs",MS_NOSUID|MS_NODEV,"mode=755"));
    OK(mkdir("home/test",0700));
}

int main(int argc,char **argv){
    int mb=argc>1?atoi(argv[1]):0;
    if (mb!=610 && mb!=810) return 1;
    OK(chdir(getenv("CONTROL") ? "/data/control" : "/data/desktop"));
    umask(0);
    OK(unshare(CLONE_NEWNS|CLONE_NEWIPC|CLONE_NEWPID|CLONE_NEWNET));
    if(getenv("TERMLAB")) {
        int sock=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0); OK(sock);
        struct ifreq nic={.ifr_name="lo"};
        OK(ioctl(sock,SIOCGIFFLAGS,&nic));
        nic.ifr_flags |= IFF_UP;
        OK(ioctl(sock,SIOCSIFFLAGS,&nic));
        close(sock);
    }
    OK(mount(NULL,"/",NULL,MS_PRIVATE|MS_REC,NULL));
    int image = getenv("PACKED")!=NULL;
    if(image)packed();
    OK(mount("none",image?"mnt":"metrics","cgroup",MS_NOSUID|MS_NODEV|MS_NOEXEC,"memory"));
    if(image)OK(chdir("mnt")); else OK(chdir("metrics"));
    rmdir("session");
    OK(mkdir("session",0755));
    put("session/memory.limit_in_bytes",mb*1048576L);
    OK(chdir(".."));
    OK(mount("none","dev","tmpfs",MS_NOSUID|MS_NOEXEC,"mode=755"));
    dev("dev/null",1,3); dev("dev/zero",1,5); dev("dev/full",1,7);
    dev("dev/random",1,8); dev("dev/urandom",1,9); dev("dev/tty",5,0);
    OK(mkdir("dev/pts",0755)); OK(mkdir("dev/shm",01777));
    OK(mount("devpts","dev/pts","devpts",MS_NOSUID|MS_NOEXEC,"mode=620,gid=5,ptmxmode=0666,newinstance"));
    if(access("dev/pts/ptmx",F_OK)==0) { OK(symlink("pts/ptmx","dev/ptmx")); }
    else { dev("dev/ptmx",5,2); } OK(symlink("/proc/self/fd","dev/fd"));
    OK(mount("tmpfs","tmp","tmpfs",MS_NODEV|MS_NOSUID,"mode=1777"));
    OK(mount("tmpfs","run","tmpfs",MS_NODEV|MS_NOSUID,"mode=755"));
    OK(mkdir("run/user",0700)); OK(chown("run/user",UID,UID));
    OK(mkdir("tmp/.X11-unix",01777)); OK(mkdir("tmp/.ICE-unix",01777));
    OK(chown("home/" PERSON,UID,UID));
    pid_t pid=fork(); OK(pid);
    if (pid){
        int status; OK(waitpid(pid,&status,0));
        return WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
    }
    OK(mount("proc","proc","proc",MS_NOSUID|MS_NODEV|MS_NOEXEC|MS_RDONLY,NULL));
    put(image?"mnt/session/tasks":"metrics/session/tasks",0);
    OK(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0));
    OK(setgroups(0,NULL));
    OK(setgid(UID));
    OK(chroot(".")); OK(chdir("/home/" PERSON)); OK(setuid(UID));
    if (geteuid()!=UID || getegid()!=UID || getpid()!=1) return 3;
    umask(022);
    clearenv();
    setenv("PATH","/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin",1);
    setenv("HOME","/home/" PERSON,1); setenv("USER",PERSON,1); setenv("LOGNAME",PERSON,1);
    setenv("LANG","C.UTF-8",1); setenv("SHELL","/bin/bash",1);
    setenv("XDG_RUNTIME_DIR","/run/user",1);
    argv[1]="bash";
    execv("/bin/bash",argv+1);
    err(2,"exec");
}
