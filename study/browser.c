// Offline ARM guest. Reuse measurement, deadline and cleanup routines only.
// The released controller, WPE process tree and sandbox are unchanged.
#define BROWSER_HELPERS_ONLY
#include "web.c"
#include <dirent.h>

#ifndef W
#define W 1920
#endif
#ifndef H
#define H 1080
#endif
_Static_assert((W==1920 && H==1080) || (W==1280 && H==720), "unexpected viewer size");
#define AT(x,y) (page[(y)*W+(x)] & 0xffffffu)
static char group[48];
static unsigned full, region;
static uint64_t bytes;
static int diagnostics;
static int64_t header_time;

static int64_t micros(clockid_t id) {
    struct timespec t;
    OK(clock_gettime(id,&t));
    return (int64_t)t.tv_sec*1000000+t.tv_nsec/1000;
}

// Only this visit's cgroup. Process totals include terminated threads.
// Individual counters cover surviving active tasks. Never log IDs or names.
struct ticks {
    int role,pid,tid;
    unsigned long user,system;
};
struct counters {
    struct ticks items[512];
    int count;
};

static void record(struct counters *c, int role, int pid, int tid) {
    char path[96], line[1024];
    if (tid) snprintf(path,sizeof path,"/proc/%d/task/%d/stat",pid,tid);
    else snprintf(path,sizeof path,"/proc/%d/stat",pid);
    FILE *f=fopen(path,"r");
    if (!f) {
        if (errno==ENOENT || errno==ESRCH) return;
        err(3,"task counters");
    }
    char *last=fgets(line,sizeof line,f) ? strrchr(line,')') : NULL;
    fclose(f);
    // Skip field 2 including embedded spaces and fields 3 through 13.
    if (last) last++;
    for (int i=3;last && i<14;i++) last=strchr(last+1,' ');
    struct ticks t={.role=role,.pid=pid,.tid=tid};
    if (!last || sscanf(last,"%lu %lu",&t.user,&t.system)!=2)
        errx(3,"invalid task counters");
    if (c->count>=512) errx(3,"too many browser tasks");
    c->items[c->count++]=t;
}

static void snapshot(struct counters *c) {
    FILE *members=fopen("cgroup.procs","r");
    if (!members) err(3,"browser members");
    int pid;
    c->count=0;
    while (fscanf(members,"%d",&pid)==1) {
        char path[80], line[256];
        snprintf(path,sizeof path,"/proc/%d/status",pid);
        FILE *status=fopen(path,"r");
        if (!status) continue;
        unsigned uid=0;
        while (fgets(line,sizeof line,status))
            if (sscanf(line,"Uid: %u",&uid)==1) break;
        fclose(status);
        if (uid<26183 || uid>26185) continue;
        int role=uid-26183;
        record(c,role,pid,0);
        snprintf(path,sizeof path,"/proc/%d/task",pid);
        DIR *tasks=opendir(path);
        if (!tasks) continue;
        struct dirent *entry;
        while ((entry=readdir(tasks))) {
            int tid=atoi(entry->d_name);
            if (tid>0) record(c,role,pid,tid);
        }
        closedir(tasks);
    }
    fclose(members);
}

static void report_cpu(const char *phase, const struct counters *before,
                       const struct counters *after) {
    const char *names[]={"ui","web","net"};
    unsigned long user[3]={0}, kernel[3]={0};
    unsigned workers[3]={0}, leaders[3]={0};
    printf("phase=%s ticks_per_second=%ld\n",phase,sysconf(_SC_CLK_TCK));
    for (int i=0;i<after->count;i++) {
        struct ticks t=after->items[i];
        for (int j=0;before && j<before->count;j++) {
            const struct ticks *b=&before->items[j];
            if (b->pid==t.pid && b->tid==t.tid && b->role==t.role) {
                t.user-=b->user;
                t.system-=b->system;
                break;
            }
        }
        int r=t.role;
        if (!t.tid) {
            user[r]+=t.user;
            kernel[r]+=t.system;
        } else if (t.user || t.system) {
            int leader=t.tid==t.pid;
            printf("phase=%s role=%s %s=%u user_ticks=%lu system_ticks=%lu\n",
                   phase,names[r],leader?"leader":"worker",
                   leader?++leaders[r]:++workers[r],t.user,t.system);
        }
    }
    for (int r=0;r<3;r++)
        printf("phase=%s role=%s total_user_ticks=%lu total_system_ticks=%lu\n",
               phase,names[r],user[r],kernel[r]);
}

static void finish(void) {
    // Let the normal viewer finish on input EOF before closing its output.
    if (keys >= 0) { close(keys); keys = -1; }
    char scratch[16384];
    struct pollfd fd = {pictures, POLLIN, 0};
    int64_t until = ms()+1500;
    while (ms() < until && poll(&fd, 1, 100) > 0 &&
           read(pictures, scratch, sizeof scratch) > 0) {}
    stop();
    free(page);
    if (chdir("..") || rmdir(group)) warn("removing browser cgroup");
}

// Each message holds a complete painting or a rectangular patch in rows.
// Wire order is little endian, matching this ARMv7 guest.
static void frame(int64_t deadline) {
    char tag[4];
    receive(tag, 4, deadline);
    if (diagnostics) header_time=micros(CLOCK_MONOTONIC);
    if (!memcmp(tag,"LWE1",4)) {
        receive(page, W*H*4, deadline);
        bytes += W*H*4;
        full++;
        return;
    }
    if (!full || memcmp(tag,"LWR1",4)) errx(3, "unexpected viewer frame %.4s",tag);
    uint16_t rect[4];
    receive(rect,sizeof rect,deadline);
    unsigned x=rect[0], y=rect[1], w=rect[2], h=rect[3];
    if (!w || !h || x+w>W || y+h>H) errx(3,"patch outside the page");
    if (w==W) receive(page+y*W, 4*w*h, deadline);
    else for (unsigned i=0; i<h; ++i) receive(page+(y+i)*W+x, 4*w, deadline);
    bytes+=4*w*h;
    region++;
}

static int readable(unsigned anchor) {
    if (AT(8,32)!=anchor || AT(8,132)!=0x315000) return 0;
    unsigned title=0, text=0;
    for (int y=8; y<90; y+=2)
        for (int x=84; x<720; x+=2) title+=AT(x,y)==0xffffff;
    for (int y=125; y<900 && y<H; y+=4)
        for (int x=88; x<1800 && x<W; x+=4) text+=AT(x,y)==0x173251;
    return title>32 && text>32;
}

static void memory(const char *stage) {
    printf("stage=%s ",stage);
    if (sample(1)!=7) errx(3,"missing WPE role");
}

int main(int argc, char **argv) {
    if ((argc!=3 && !(argc==4 && !strcmp(argv[3],"--cpu"))) ||
        geteuid() || access("/data/desk-web",X_OK))
        errx(1,"run /data/browser 610 FIXTURE [--cpu] in the private guest");
    long mb=atol(argv[1]);
    int probe=strstr(argv[2],"-probe")!=NULL || !strcmp(argv[2],"light");
    diagnostics=probe || argc==4;
    unsigned anchor=(!strcmp(argv[2],"plain") || !strcmp(argv[2],"plain-probe")) ? 0x245993 :
                    (!strcmp(argv[2],"medium") || !strcmp(argv[2],"medium-probe")) ? 0x007960 :
                    (!strcmp(argv[2],"heavy") || !strcmp(argv[2],"heavy-probe") ||
                     !strcmp(argv[2],"light")) ? 0x9e460c : 0;
    if (!anchor || (mb!=610 && mb!=810)) errx(1,"invalid fixture or budget");
    setvbuf(stdout,NULL,_IOLBF,0);
    OK(unshare(CLONE_NEWNS | CLONE_NEWNET));
    OK(mount(NULL,"/",NULL,MS_PRIVATE|MS_REC,NULL));
    OK(mount("none",MOUNT,"cgroup",MS_NOSUID|MS_NODEV|MS_NOEXEC,"memory"));
    OK(chdir(MOUNT));
    snprintf(group,sizeof group,"browser-%d",getpid());
    OK(mkdir(group,0755)); OK(chdir(group));
    put("memory.limit_in_bytes",mb*1048576);
    if (number("memory.limit_in_bytes")!=mb*1048576) errx(2,"wrong memory budget");
    page=calloc(W*H,4);
    if (!page) err(2,"page");
    int in[2], out[2];
    OK(pipe2(in,O_CLOEXEC)); OK(pipe2(out,O_CLOEXEC));
    signal(SIGPIPE,SIG_IGN);
    printf("fixture=%s guest_limit_MiB=%ld canvas=%dx%d\n",argv[2],mb,W,H);
    int64_t start=ms();
    session=fork(); OK(session);
    if (!session) {
        put("tasks",0);
        OK(chdir("/"));
        OK(dup2(in[0],STDIN_FILENO)); OK(dup2(out[1],STDOUT_FILENO));
        char *args[]={"/data/desk-web","open",argv[2],NULL};
        char *env[]={NULL};
        execve(args[0],args,env);
        err(2,"controller");
    }
    close(in[0]); close(out[1]);
    keys=in[1]; pictures=out[0];
    atexit(finish);
    int seen=0;
    for (;;) {
        frame(start+60000);
        if (!seen && readable(anchor)) {
            printf("readable_ms=%lld anchor=%06x\n",(long long)(ms()-start),anchor);
            seen=1;
        }
        if (AT(40,40)==0xe40000) errx(3,"a local image failed");
        if (seen && AT(40,40)==0x43d584) break;
    }
    printf("loaded_ms=%lld\n",(long long)(ms()-start));
    usleep(500000);
    memory("loaded");
    struct counters loaded,scrolled;
    int64_t waiting=0,streaming=0,receiver=0;
    if (diagnostics) {
        snapshot(&loaded);
        receiver=micros(CLOCK_PROCESS_CPUTIME_ID);
    }
    unsigned before=full, patches=region, last=0, changes=0, timed=0;
    uint64_t initial=bytes;
    int64_t begin=ms(), first=-1, elapsed=0;
    if (write(keys,"D",1)!=1) err(3,"ArrowDown");
    while (last < 240) {
        int64_t start_read=diagnostics ? micros(CLOCK_MONOTONIC) : 0;
        frame(begin+20000);
        if (diagnostics) {
            waiting+=header_time-start_read;
            streaming+=micros(CLOCK_MONOTONIC)-header_time;
        }
        elapsed=ms()-begin;
        unsigned step=AT(8,132)-0x315000;
        if (step>240 || AT(8,140)!=0x315001+step || step<last)
            errx(3,"scroll ruler invalid at %06x %06x",AT(8,132),AT(8,140));
        if (step==last) continue;
        if (!changes) first=elapsed;
        last=step; changes++;
        if (elapsed<=4000) timed++;
    }
    if (diagnostics) {
        receiver=micros(CLOCK_PROCESS_CPUTIME_ID)-receiver;
        snapshot(&scrolled);
        report_cpu("loaded",NULL,&loaded);
        report_cpu("scroll",&loaded,&scrolled);
        // Waiting includes main-thread work and IPC scheduling. The interval
        // after the tag includes sender stalls as well as the payload transfer.
        printf("wait_tag_us=%lld receive_payload_us=%lld receiver_cpu_us=%lld\n",
               (long long)waiting,(long long)streaming,(long long)receiver);
    }
    printf("first_motion_ms=%lld changed_4s=%u fps_4s=%.2f final_ms=%lld "
           "changed_total=%u distance_px=%u full=%u patches=%u pixel_bytes=%llu\n",
           (long long)first,timed,timed/4.0,(long long)elapsed,changes,last*8,
           full-before,region-patches,(unsigned long long)(bytes-initial));
    if (probe) {
        // Also accept a separately damaged stamp immediately after the final paint.
        while (AT(W-12,20)!=0x47d1b2) frame(begin+20000);
        printf("raf_ticks=%u raf_total_us=%u raf_first_us=%u raf_max_gap_us=%u "
               "scroll_call_us=%u layout_read_us=%u script_body_us=%u decode_wait_us=%u\n",
               AT(W-76,20),AT(W-68,20),AT(W-60,20),AT(W-52,20),
               AT(W-44,20),AT(W-36,20),AT(W-28,20),AT(W-20,20));
    }
    memory("scrolled");
    return 0;
}
