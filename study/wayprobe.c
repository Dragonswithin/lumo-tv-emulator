// SPDX-License-Identifier: GPL-2.0-or-later
// Private one-output guest only. Link -lwayland-client -lxkbcommon.
// Uses SHM files in the test user's runtime directory. No memfd dependency.
#define _GNU_SOURCE
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

typedef struct wl_proxy Proxy;
typedef struct wl_interface Iface;
typedef struct wl_message Message;

// The small subset of the protocol ABI used by this instrument.
static const Iface *buffer_arg[] = {&wl_buffer_interface};
static const Message frame_req[] = {
    {"copy","o",buffer_arg}, {"destroy","",NULL}, {"copy_with_damage","2o",buffer_arg}
};
static const Message frame_ev[] = {
    {"buffer","uuuu",NULL}, {"flags","u",NULL}, {"ready","uuu",NULL},
    {"failed","",NULL}, {"damage","2uuuu",NULL}, {"linux_dmabuf","3uuu",NULL},
    {"buffer_done","3",NULL}
};
static const Iface frame_if = {"zwlr_screencopy_frame_v1",3,3,frame_req,7,frame_ev};
static const Iface *capture_args[] = {&frame_if,NULL,&wl_output_interface};
static const Message capture_req[] = {{"capture_output","nio",capture_args}};
static const Iface capture_if = {"zwlr_screencopy_manager_v1",3,1,capture_req,0,NULL};
static const Message pointer_req[] = {
    {"motion","uff",NULL}, {"motion_absolute","uuuuu",NULL}, {"button","uuu",NULL},
    {"axis","uuf",NULL}, {"frame","",NULL}, {"axis_source","u",NULL},
    {"axis_stop","uu",NULL}, {"axis_discrete","uufi",NULL}, {"destroy","",NULL}
};
static const Iface pointer_if = {"zwlr_virtual_pointer_v1",1,9,pointer_req,0,NULL};
static const Iface *pointer_args[] = {&wl_seat_interface,&pointer_if};
static const Message vp_req[] = {{"create_virtual_pointer","?on",pointer_args}};
static const Iface vp_if = {"zwlr_virtual_pointer_manager_v1",1,1,vp_req,0,NULL};
static const Message keyboard_req[] = {
    {"keymap","uhu",NULL}, {"key","uuu",NULL}, {"modifiers","uuuu",NULL},
    {"destroy","",NULL}
};
static const Iface keyboard_if = {"zwp_virtual_keyboard_v1",1,4,keyboard_req,0,NULL};
static const Iface *keyboard_args[] = {&wl_seat_interface,&keyboard_if};
static const Message vk_req[] = {{"create_virtual_keyboard","on",keyboard_args}};
static const Iface vk_if = {"zwp_virtual_keyboard_manager_v1",1,1,vk_req,0,NULL};

static struct wl_display *d;
static struct wl_shm *shm;
static struct wl_shm_pool *pool;
static struct wl_buffer *buffer;
static struct wl_output *output;
static struct wl_seat *seat;
static Proxy *capture, *pointer_manager, *keyboard_manager, *pointer, *inflight;
static int listing, incremental, inverted;
static uint32_t width, height, stride, format;
static char *pixels, *layer;
static struct rect {uint32_t x,y,w,h;} rects[4096];
static unsigned nrects, paints, changed, regions;
static uint64_t total, max_bytes;
static double copy_time,ready_at,copied_at;
static struct rect roi;

// Require two changes at least 48 px apart in the text area. This ignores
// the caret by itself and everything outside the terminal, such as the clock.
static int wide_change(struct rect a,unsigned y,char *dst,char *src,int *first) {
    if (y<roi.y || y>=roi.y+roi.h) return 0;
    unsigned lo=a.x>roi.x?a.x:roi.x;
    unsigned hi=a.x+a.w<roi.x+roi.w?a.x+a.w:roi.x+roi.w;
    if (hi<=lo) return 0;
    dst+=(lo-a.x)*4;
    src+=(lo-a.x)*4;
    if (!memcmp(dst,src,(hi-lo)*4)) return 0;
    for (unsigned i=lo;i<hi;i++,dst+=4,src+=4) {
        if (!memcmp(dst,src,4)) continue;
        if (*first<0) *first=i;
        if (abs((int)i-*first)>=48) return 1;
    }
    return 0;
}

static double now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC,&ts)) err(2,"clock");
    return ts.tv_sec+1e-9*ts.tv_nsec;
}
static uint32_t stamp(void) { return (uint32_t)(uint64_t)(now()*1000); }

static int temporary(size_t size) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || dir[0]!='/') errx(2,"Set XDG_RUNTIME_DIR");
    char path[512];
    if (snprintf(path,sizeof path,"%s/probe.XXXXXX",dir) >= (int)sizeof path)
        errx(2,"Runtime path too long");
    int fd = mkstemp(path);
    if (fd<0 || unlink(path) || ftruncate(fd,size)) err(2,"private SHM");
    return fd;
}

static void global(void *data,struct wl_registry *r,uint32_t id,const char *name,uint32_t v) {
    (void)data;
    if (listing) printf("%s %u\n",name,v);
#define BIND(var,iface,minver) \
    if (!var && !strcmp(name,(iface).name) && v>=minver) \
        var=wl_registry_bind(r,id,&(iface),v<(uint32_t)(iface).version?v:(uint32_t)(iface).version)
    BIND(capture,capture_if,2);
    BIND(pointer_manager,vp_if,1);
    BIND(keyboard_manager,vk_if,1);
#undef BIND
    if (!output && !strcmp(name,"wl_output")) output=wl_registry_bind(r,id,&wl_output_interface,1);
    if (!shm && !strcmp(name,"wl_shm")) shm=wl_registry_bind(r,id,&wl_shm_interface,1);
    if (!seat && !strcmp(name,"wl_seat")) seat=wl_registry_bind(r,id,&wl_seat_interface,1);
}
static void gone(void *data,struct wl_registry *r,uint32_t id) {
    (void)data; (void)r; (void)id;
}
static const struct wl_registry_listener registry = {global,gone};

static void allocate(uint32_t fmt,uint32_t w,uint32_t h,uint32_t pitch) {
    if (fmt!=WL_SHM_FORMAT_ARGB8888 && fmt!=WL_SHM_FORMAT_XRGB8888 &&
        fmt!=WL_SHM_FORMAT_ABGR8888 && fmt!=WL_SHM_FORMAT_XBGR8888)
        errx(2,"Unsupported pixel format %#x",fmt);
    if (!w || !h || w>4096 || h>4096 || pitch<w*4 || pitch>65536)
        errx(2,"Invalid screen dimensions");
    if (pool) {
        if (fmt!=format || w!=width || h!=height || pitch!=stride)
            errx(2,"Output changed");
        return;
    }
    width=w; height=h; stride=pitch; format=fmt;
    int fd=temporary(pitch*h);
    pixels=mmap(NULL,pitch*h,PROT_READ,MAP_SHARED,fd,0);
    layer=malloc(w*h*4);
    if (pixels==MAP_FAILED || !layer) err(2,"screen buffers");
    pool=wl_shm_create_pool(shm,fd,pitch*h);
    close(fd);
}

static void submit(Proxy *f) {
    if (!pool) errx(2,"Screencopy did not offer SHM");
    buffer=wl_shm_pool_create_buffer(pool,0,width,height,stride,format);
    wl_proxy_marshal(f,incremental?2:0,buffer);
}

// The compositor supplies a full SHM image. Only damage is copied from it
// into our cached screen. Count identical repaints in bytes but not in fps.
static void paint(void) {
    double start=now();
    int different=0,first=-1;
    uint64_t bytes=0;
    if (!incremental || !nrects) {
        nrects=1;
        rects[0]=(struct rect){0,0,width,height};
    }
    for (unsigned i=0;i<nrects;i++) {
        struct rect a=rects[i];
        if (a.x>width || a.y>height || a.w>width-a.x || a.h>height-a.y)
            errx(2,"Damage outside output");
        for (uint32_t j=a.y;j<a.y+a.h;j++) {
            char *src=pixels+(inverted?height-1-j:j)*stride+a.x*4;
            char *dst=layer+(j*width+a.x)*4;
            if (incremental && !different)
                different=roi.w?wide_change(a,j,dst,src,&first):memcmp(dst,src,a.w*4)!=0;
            memcpy(dst,src,a.w*4);
        }
        bytes+=a.w*a.h*4;
    }
    if (incremental) {
        changed+=different;
        paints++;
        regions+=nrects;
        total+=bytes;
        if (bytes>max_bytes) max_bytes=bytes;
        copy_time+=now()-start;
    }
}

static int dispatch_frame(const void *data,void *target,uint32_t op,
                          const Message *msg,union wl_argument *a) {
    Proxy *f=target;
    (void)data; (void)msg;
    switch (op) {
    case 0:
        allocate(a[0].u,a[1].u,a[2].u,a[3].u);
        if (wl_proxy_get_version(f)<3) submit(f);
        break;
    case 1: inverted=a[0].u & 1; break;
    case 2:
        ready_at=now();
        paint();
        copied_at=now();
        wl_buffer_destroy(buffer);
        wl_proxy_marshal_flags(f,1,NULL,wl_proxy_get_version(f),WL_MARSHAL_FLAG_DESTROY);
        inflight=NULL;
        break;
    case 3: errx(2,"Compositor failed screencopy");
    case 4:
        if (nrects>=sizeof rects/sizeof rects[0]) errx(2,"Too many rectangles");
        rects[nrects++]=(struct rect){a[0].u,a[1].u,a[2].u,a[3].u};
        break;
    case 5: break; // DMA-BUF isn't used for CPU-rendered frames.
    case 6: submit(f); break;
    }
    return 0;
}

static void request(void) {
    nrects=0;
    inverted=0;
    // Exclude the cursor so pointer motion alone cannot count as a window drag.
    inflight=wl_proxy_marshal_constructor(capture,0,&frame_if,NULL,0,output);
    if (!inflight || wl_proxy_add_dispatcher(inflight,dispatch_frame,NULL,NULL))
        err(2,"Request screencopy");
}

static void sync_display(void) {
    if (wl_display_roundtrip(d)<0) err(2,"Wayland sync");
}

static void picture(const char *path) {
    FILE *f=!strcmp(path,"-")?stdout:fopen(path,"wb");
    if (!f) err(2,"shot");
    fprintf(f,"P6\n%u %u\n255\n",width,height);
    int red_first=(format==WL_SHM_FORMAT_ABGR8888 || format==WL_SHM_FORMAT_XBGR8888);
    uint32_t *p=(uint32_t *)layer;
    unsigned char row[3*width];
    for (uint32_t j=0;j<height;j++) {
        for (uint32_t i=0;i<width;i++,p++) {
            row[3*i]=*p>>(red_first?0:16);
            row[3*i+1]=*p>>8;
            row[3*i+2]=*p>>(red_first?16:0);
        }
        if (fwrite(row,1,3*width,f)!=3*width) err(2,"writing shot");
    }
    if (fclose(f)) err(2,"close shot");
}

static Proxy *keyboard_open(struct xkb_keymap **result) {
    if (!keyboard_manager || !seat) errx(2,"No virtual keyboard or seat");
    struct xkb_context *ctx=xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!ctx) errx(2,"xkb context");
    struct xkb_rule_names names={.layout="us"};
    struct xkb_keymap *map=xkb_keymap_new_from_names(ctx,&names,XKB_KEYMAP_COMPILE_NO_FLAGS);
    xkb_context_unref(ctx);
    if (!map) errx(2,"US keyboard map unavailable");
    char *text=xkb_keymap_get_as_string(map,XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!text) errx(2,"xkb keymap text");
    size_t size=strlen(text)+1;
    int fd=temporary(size);
    if (write(fd,text,size)!=(ssize_t)size) err(2,"writing keymap");
    free(text);
    Proxy *keyboard=wl_proxy_marshal_constructor(keyboard_manager,0,&keyboard_if,seat,NULL);
    wl_proxy_marshal(keyboard,0,WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,fd,(uint32_t)size);
    close(fd);
    sync_display();
    if (result) *result=map;
    else xkb_keymap_unref(map);
    return keyboard;
}

static uint32_t keycode(struct xkb_keymap *map,const char *name) {
    if (!strcasecmp(name,"ctrl")) return 29;
    if (!strcasecmp(name,"shift")) return 42;
    if (!strcasecmp(name,"alt")) return 56;
    if (!strcasecmp(name,"super")) return 125;
    xkb_keysym_t sym=xkb_keysym_from_name(name,XKB_KEYSYM_CASE_INSENSITIVE);
    for (xkb_keycode_t i=xkb_keymap_min_keycode(map);sym && i<=xkb_keymap_max_keycode(map);i++) {
        const xkb_keysym_t *syms;
        if (xkb_keymap_key_get_syms_by_level(map,i,0,0,&syms)>0 && syms[0]==sym && i>=8)
            return i-8;
    }
    errx(2,"Unknown key");
}

static void edge(Proxy *k,struct xkb_state *s,uint32_t code,uint32_t down) {
    wl_proxy_marshal(k,1,stamp(),code,down);
    if (xkb_state_update_key(s,code+8,down?XKB_KEY_DOWN:XKB_KEY_UP))
        wl_proxy_marshal(k,2,xkb_state_serialize_mods(s,XKB_STATE_MODS_DEPRESSED),
                         xkb_state_serialize_mods(s,XKB_STATE_MODS_LATCHED),
                         xkb_state_serialize_mods(s,XKB_STATE_MODS_LOCKED),
                         xkb_state_serialize_layout(s,XKB_STATE_LAYOUT_EFFECTIVE));
}

static void chord(Proxy *keyboard,struct xkb_keymap *map,char *name,int ms) {
    if (ms<1 || ms>5000) errx(2,"Hold for 1-5000 ms");
    struct xkb_state *state=xkb_state_new(map);
    if (!state) errx(2,"xkb state");
    uint32_t codes[5];
    int first=!strncmp(name,"first:",6);
    if (first) name+=6;
    unsigned n=0;
    while (name) {
        if (n==5) errx(2,"Too many keys");
        codes[n++]=keycode(map,strsep(&name,"+"));
    }
    for (unsigned i=0;i<n;i++) edge(keyboard,state,codes[i],1);
    sync_display();
    usleep(ms*1000u);
    if (first) {
        for (unsigned i=0;i<n;i++) edge(keyboard,state,codes[i],0);
    } else {
        while (n) edge(keyboard,state,codes[--n],0);
    }
    sync_display();
    xkb_state_unref(state);
}

static void send_key(char *name,int ms) {
    struct xkb_keymap *map;
    Proxy *keyboard=keyboard_open(&map);
    chord(keyboard,map,name,ms);
    xkb_keymap_unref(map);
}

// Keep one damage request armed across quiet intervals. Never block for a
// last frame after the timed interval when the terminal has already stopped.
static int next_paint(double deadline) {
    if (!inflight) request();
    while (inflight) {
        double left=deadline-now();
        if (left<=0) return 0;
        struct timespec wait={(time_t)left,(long)((left-(time_t)left)*1e9)};
        if (wl_display_dispatch_timeout(d,&wait)<0) err(2,"terminal frames");
    }
    return 1;
}

static void trigger(Proxy *keyboard,uint32_t code) {
    wl_proxy_marshal(keyboard,1,stamp(),code,1u);
    wl_proxy_marshal(keyboard,1,stamp(),code,0u);
    if (wl_display_flush(d)<0 && errno!=EAGAIN) err(2,"terminal trigger");
}

static int bar_visible(uint32_t rgb) {
    if (format==WL_SHM_FORMAT_ABGR8888 || format==WL_SHM_FORMAT_XBGR8888)
        rgb=((rgb&255)<<16)|(rgb&0xff00)|(rgb>>16);
    unsigned count=0;
    for (unsigned y=roi.y;y<roi.y+roi.h;y++) {
        uint32_t *row=(uint32_t *)layer+y*width;
        for (unsigned x=roi.x;x<roi.x+roi.w;x++)
            if ((row[x]&0xffffff)==rgb && ++count==300) return 1;
    }
    return 0;
}

static int compare_ms(const void *a,const void *b) {
    double x=*(const double *)a,y=*(const double *)b;
    return (x>y)-(x<y);
}

static void terminal(int echo,int n) {
    if (roi.x>=width || roi.y>=height || roi.w>width-roi.x || roi.h>height-roi.y ||
        roi.w<64 || !roi.h || n<1 || n>60) errx(2,"Invalid terminal region or duration");
    Proxy *keyboard=keyboard_open(NULL);
    incremental=1;
    double idle=now()+1;
    while (next_paint(idle)) {}
    printf("terminal %ux%u idle_s=1 idle_paints=%u idle_wide_changes=%u\n",width,height,paints,changed);
    changed=paints=regions=0;
    total=max_bytes=0;
    copy_time=0;
    if (echo) {
        double ms[60];
        for (int i=0;i<n;i++) {
            double rest=now()+.15;
            while (next_paint(rest)) {}
            uint32_t rgb=(i%2)?0xdb4799:0x25c473;
            if (bar_visible(rgb)) errx(1,"Stale echo marker before sample %d",i+1);
            double start=now();
            trigger(keyboard,i%2?48:30); // b or a
            do {
                if (!next_paint(start+3)) errx(1,"Missing echo marker at sample %d",i+1);
            } while (!bar_visible(rgb));
            ms[i]=(ready_at-start)*1000;
            printf("echo sample=%d ready_ms=%.2f copied_ms=%.2f\n",i+1,ms[i],(copied_at-start)*1000);
        }
        qsort(ms,n,sizeof(ms[0]),compare_ms);
        printf("echo samples=%d min_ms=%.2f median_ms=%.2f p95_ms=%.2f max_ms=%.2f\n",n,
               ms[0],(ms[(n-1)/2]+ms[n/2])*.5,ms[(n*95+99)/100-1],ms[n-1]);
    } else {
        clock_t cpu=clock();
        double start=now();
        trigger(keyboard,31); // s
        while (next_paint(start+n)) {}
        double elapsed=now()-start;
        printf("flood seconds=%.3f paints=%u frames=%u fps=%.2f rects=%u bytes=%llu "
               "bytes_per_frame=%llu peak=%llu copy_s=%.3f helper_cpu_s=%.3f "
               "shm_bytes_per_paint=%u\n",elapsed,paints,changed,changed/elapsed,regions,
               (unsigned long long)total,(unsigned long long)(changed?total/changed:0),
               (unsigned long long)max_bytes,copy_time,(double)(clock()-cpu)/CLOCKS_PER_SEC,stride*height);
        if (!changed) errx(1,"No wide terminal changes");
    }
}

static void motion(int x,int y) {
    if (x<0 || y<0 || x>=(int)width || y>=(int)height) errx(2,"Outside output");
    wl_proxy_marshal(pointer,1,stamp(),(uint32_t)x,(uint32_t)y,width,height);
    wl_proxy_marshal(pointer,4);
}

static void button(uint32_t pressed) {
    wl_proxy_marshal(pointer,2,stamp(),0x110u,pressed);
    wl_proxy_marshal(pointer,4);
    sync_display();
}

// Keep both seat capabilities present across selection and both shortcuts.
// Require the disposable terminal fixture and its two colour patches first.
static int copy_sample(void) {
    if (!getuid() || width!=1920 || height!=1080 ||
        !getenv("XDG_RUNTIME_DIR") || strcmp(getenv("XDG_RUNTIME_DIR"),"/run/user") ||
        access("/run/user/echo.status",R_OK))
        errx(2,"Expected private terminal fixture");
    struct xkb_keymap *map;
    Proxy *keyboard=keyboard_open(&map);
    char sample[]="t",copy[]="ctrl+shift+c",paste[]="ctrl+shift+v";
    chord(keyboard,map,sample,50);
    usleep(450000);
    if (!next_paint(now()+2)) errx(1,"No sample frame");
    roi=(struct rect){0,340,1400,495};
    int indexed=bar_visible(0xff5f00),rgb=bar_visible(0x1c6b5b);
    printf("sample indexed_202=%d truecolour=%d\n",indexed,rgb);
    if (!rgb) errx(1,"No terminal sample marker");
    // The 114-column grid puts the middle of column 23 at x=377.
    // Compare only the word's neighbourhood. Screencopy omits the pointer.
    enum { X=260,Y=177,W=270,H=164 };
    uint32_t before[H][W];
    for (int j=0;j<H;j++)
        memcpy(before[j],(uint32_t *)layer+(Y+j)*width+X,sizeof before[j]);
    motion(382,247);
    sync_display();
    usleep(120000);
    for (int i=0;i<2;i++) {
        button(1);
        usleep(35000);
        button(0);
        usleep(80000);
    }
    usleep(240000);
    if (!next_paint(now()+2)) errx(1,"No selection frame");
    unsigned diff=0;
    for (int j=0;j<H;j++)
        for (int i=0;i<W;i++)
            diff+=before[j][i]!=((uint32_t *)layer)[(Y+j)*width+X+i];
    printf("sample selection_changed_pixels=%u\n",diff);
    picture("/home/Home/selection.ppm");
    if (diff<500) errx(1,"No visible text selection");
    chord(keyboard,map,copy,60);
    usleep(400000);
    chord(keyboard,map,paste,60);
    usleep(400000);
    xkb_keymap_unref(map);
    return !indexed;
}

// Allow one pending capture. If the desktop has no new pixels, keep sending
// input at the requested cadence instead of blocking on the next picture.
static void benchmark(const char *mode,int x,int y,int ticks,int hz) {
    int drag=!strcmp(mode,"drag");
    if (ticks<1 || ticks>1000 || hz<1 || hz>120 || ticks>hz*30) errx(2,"Bad duration");
    if (drag) button(1);
    usleep(100000);
    incremental=1;
    clock_t cpu=clock();
    double start=now(),period=1.0/hz;
    for (int i=0;i<ticks;i++) {
        double deadline=now()+period;
        if (!inflight) request();
        if (drag) {
            int step=(30-abs(i%60-30))*6;
            motion(x+(x<(int)width/2?step:-step),y);
        } else {
            wl_proxy_marshal(pointer,5,WL_POINTER_AXIS_SOURCE_WHEEL);
            wl_proxy_marshal(pointer,7,stamp(),WL_POINTER_AXIS_VERTICAL_SCROLL,
                             wl_fixed_from_int(15),1);
            wl_proxy_marshal(pointer,4);
        }
        for (;;) {
            if (wl_display_flush(d)<0 && errno!=EAGAIN) err(2,"Wayland flush");
            double remaining=deadline-now();
            if (remaining<=0) break;
            struct timespec limit={0,(long)(remaining*1e9)};
            if (limit.tv_nsec>=1000000000L) { limit.tv_sec=1; limit.tv_nsec=0; }
            if (wl_display_dispatch_timeout(d,&limit)<0) err(2,"Wayland events");
        }
    }
    double elapsed=now()-start;
    double helper=(double)(clock()-cpu)/CLOCKS_PER_SEC;
    printf("%s %ux%u source=screencopy ticks=%d seconds=%.3f paints=%u frames=%u fps=%.2f "
           "rects=%u bytes=%llu bytes_per_frame=%llu peak=%llu copy_s=%.3f helper_cpu_s=%.3f "
           "shm_bytes_per_paint=%u\n", mode,width,height,ticks,elapsed,paints,changed,
           changed/elapsed,regions,(unsigned long long)total,
           (unsigned long long)(changed?total/changed:0),(unsigned long long)max_bytes,
           copy_time,helper,stride*height);
    if (drag) button(0);
    if (!changed) errx(1,"No changed frames");
}

int main(int argc,char **argv) {
    if (argc<2) errx(2,"list | shot FILE | key [first:]KEY | hold KEY MS | copy-sample | echo/flood X Y W H COUNT | move/click/double-click X Y | drag/scroll X Y TICKS [HZ]");
    alarm(50);
    const char *op=argv[1];
    listing=!strcmp(op,"list");
    d=wl_display_connect(NULL);
    if (!d) err(2,"Wayland connection");
    struct wl_registry *r=wl_display_get_registry(d);
    wl_registry_add_listener(r,&registry,NULL);
    sync_display();
    if (listing) return 0;
    if (argc==2 && !strcmp(op,"keys")) {
        // A single device stays attached like the bridge's keyboard.
        // Wait for the compositor between each synthetic chord.
        alarm(180);
        struct xkb_keymap *map;
        Proxy *keyboard=keyboard_open(&map);
        char line[80];
        puts("ready");
        fflush(stdout);
        while (fgets(line,sizeof line,stdin)) {
            char *end=strchr(line,'\n');
            if (!end || end==line) errx(2,"Expected one test chord");
            *end=0;
            chord(keyboard,map,line,45);
            puts("ok");
            fflush(stdout);
        }
        xkb_keymap_unref(map);
        wl_display_disconnect(d);
        return 0;
    }
    if ((argc==3 && !strcmp(op,"key")) || (argc==4 && !strcmp(op,"hold"))) {
        send_key(argv[2],argc==4?atoi(argv[3]):30);
        return 0;
    }
    if (!capture || !output || !shm) errx(2,"Need screencopy v2+, output and wl_shm");
    request();
    while (inflight) if (wl_display_dispatch(d)<0) err(2,"Initial frame");
    if (argc==7 && (!strcmp(op,"echo") || !strcmp(op,"flood"))) {
        alarm(90);
        roi=(struct rect){atoi(argv[2]),atoi(argv[3]),atoi(argv[4]),atoi(argv[5])};
        terminal(!strcmp(op,"echo"),atoi(argv[6]));
        return 0;
    }
    if (!strcmp(op,"files")) {
        // Require the cyan selection bar in the content area of Yazi.
        uint32_t *p=(void *)layer;
        int seen=0;
        for (unsigned y=117; y<220; ++y) for (unsigned x=42; x<460; ++x) {
            uint32_t v=p[y*width+x]&0xffffff;
            seen += v==0x24acd4 || v==0xd4ac24;
        }
        return seen<400;
    }
    if (!strcmp(op,"first")) {
        uint32_t *p=(void *)layer;
        uint32_t bar=p[width*4+4]&0xffffff, paper=p[width*height/2]&0xffffff;
        return !bar || !paper || bar==paper;
    }
    if (argc==3 && !strcmp(op,"shot")) {
        picture(argv[2]);
        return 0;
    }
    if (!pointer_manager || !seat) errx(2,"No virtual pointer or seat");
    if (argc==2 && !strcmp(op,"copy-sample")) {
        pointer=wl_proxy_marshal_constructor(pointer_manager,0,&pointer_if,seat,NULL);
        sync_display();
        motion(377,247);
        sync_display();
        return copy_sample();
    }
    if (argc<4) errx(2,"Missing coordinates");
    int x=atoi(argv[2]), y=atoi(argv[3]);
    pointer=wl_proxy_marshal_constructor(pointer_manager,0,&pointer_if,seat,NULL);
    sync_display();
    motion(x,y);
    sync_display();
    if (!strcmp(op,"move")) return 0;
    if (!strcmp(op,"menu") && argc==6) {
        button(1);
        button(0);
        usleep(650000);
        motion(60,atoi(argv[4])+5);
        sync_display();
        usleep(90000);
        motion(69,atoi(argv[4]));
        sync_display();
        usleep(320000);
        request();
        while (inflight) if (wl_display_dispatch(d)<0) err(2,"Menu frame");
        picture(argv[5]);
    } else if (!strcmp(op,"click") || !strcmp(op,"double-click")) {
        if (!strcmp(op,"double-click")) {
            button(1);
            button(0);
            sync_display();
            usleep(80000);
        }
        button(1);
        button(0);
    } else if ((!strcmp(op,"drag") || !strcmp(op,"scroll")) && argc>=5) {
        benchmark(op,x,y,atoi(argv[4]),argc>=6?atoi(argv[5]):30);
    } else errx(2,"Unknown probe command");
    wl_display_disconnect(d);
    return 0;
}
