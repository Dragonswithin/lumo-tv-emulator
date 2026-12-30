// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/shm.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC,&ts)) {perror("clock_gettime");exit(2);}
    return ts.tv_sec+ts.tv_nsec*1e-9;
}
static void test(const char *name,long v) {
    printf("%s=%s\n",name,v>=0?"ok":strerror(errno));
}
static void probe(void){
    struct timespec ts;
    sigset_t mask; sigemptyset(&mask); sigaddset(&mask,SIGUSR1);
    printf("uid=%d long=%d time_t=%d cpus=%ld\n",getuid(),(int)sizeof(long),(int)sizeof(time_t),sysconf(_SC_NPROCESSORS_ONLN));
    test("clock64",syscall(403,CLOCK_MONOTONIC,&ts));  // ARM EABI
    test("clock",clock_gettime(CLOCK_MONOTONIC,&ts));
    test("epoll",epoll_create1(0));
    test("timerfd",timerfd_create(CLOCK_MONOTONIC,0));
    test("signalfd",signalfd(-1,&mask,0));
    test("memfd",syscall(385,"test",0));
    test("inotify",inotify_init1(0));
    int id=shmget(IPC_PRIVATE,4096,IPC_CREAT|0600);
    test("sysv-shm",id); if(id>=0)shmctl(id,IPC_RMID,0);
    test("posix-shm",shm_open("/probe",O_CREAT|O_RDWR,0600)); shm_unlink("/probe");
    int pty=posix_openpt(O_RDWR|O_NOCTTY);
    test("pty",pty<0?-1:unlockpt(pty));
    fflush(stdout);
    if (!fork()) {test("userns",unshare(CLONE_NEWUSER));fflush(stdout);_exit(0);}
    wait(NULL);
    test("seccomp-prctl",prctl(PR_GET_SECCOMP,0,0,0,0));
    test("seccomp-syscall",syscall(383,0,0,0));
}
static long value(const char *path){
    long n=-1;
    char real[128];
    if(access("/mnt/session",F_OK)==0){
        snprintf(real,sizeof real,"/mnt/%s",path+9);
        path=real;
    }
    FILE *fp=fopen(path,"r");
    if(fp) {if(fscanf(fp,"%ld",&n)!=1)n=-1;fclose(fp);}
    return n;
}
int main(int argc,char **argv){
    if(argc<2)return 2;
    if(!strcmp(argv[1],"kernel")){probe();return 0;}
    double at=now();
    if(!strcmp(argv[1],"time")) {printf("%.3f\n",at);return 0;}
    int memory=strcmp(argv[1],"ticks");
    char path[128],line[1024];
    long total=0, ticks=0;
    DIR *proc=opendir("/proc");
    struct dirent *de;
    while((de=readdir(proc))){
        int pid=atoi(de->d_name);
        if(!pid||pid==getpid()) continue;
        snprintf(path,sizeof path,"/proc/%d/stat",pid);
        FILE *fp=fopen(path,"r");
        if(!fp)continue;
        char *end=fgets(line,sizeof line,fp)?strrchr(line,')'):NULL;
        fclose(fp);
        if(!end)continue;
        *end++=0;
        char *token=strtok(end," ");
        for(int i=3;token && i<=17;i++,token=strtok(NULL," ")) if(i>=14)ticks+=atol(token);
        if(!memory)continue;
        if(argc>2)printf(" %s",strchr(line,'(')+1);
        snprintf(path,sizeof path,"/proc/%d/smaps",pid);
        fp=fopen(path,"r");
        if(!fp)continue;
        long pss=0;
        while(fgets(line,sizeof line,fp))if(!strncmp(line,"Pss:",4))pss+=atol(line+4);
        fclose(fp);
        if(argc>2)printf("=%ld",pss);
        total+=pss;
    }
    closedir(proc);
    if(argc>2)putchar('\n');
    printf("%s %.3f cpu=%.2f",argv[1],at,ticks/(double)sysconf(_SC_CLK_TCK));
    if(memory)printf(" pss_kib=%ld cgroup_kib=%ld peak_kib=%ld fails=%ld",total,
        value("/metrics/session/memory.usage_in_bytes")/1024,
        value("/metrics/session/memory.max_usage_in_bytes")/1024,
        value("/metrics/session/memory.failcnt"));
    putchar('\n');
}
