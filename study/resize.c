// SPDX-License-Identifier: GPL-2.0-or-later
// One regression check of the desktop's private, unsealed buffers. Offline guest only.
#define _GNU_SOURCE
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "xdg.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *base;
static int configured;
static void add(void *p, struct wl_registry *r, uint32_t id, const char *i, uint32_t v) {
    if (!strcmp(i,"wl_compositor")) compositor=wl_registry_bind(r,id,&wl_compositor_interface,1);
    if (!strcmp(i,"wl_shm")) shm=wl_registry_bind(r,id,&wl_shm_interface,1);
    if (!strcmp(i,"xdg_wm_base")) base=wl_registry_bind(r,id,&xdg_wm_base_interface,1);
}
static void gone(void *p, struct wl_registry *r, uint32_t id) {}
static void configure(void *p, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s,serial);
    configured=1;
}
static void ping(void *p, struct xdg_wm_base *b, uint32_t serial) {
    xdg_wm_base_pong(b,serial);
}
static const struct wl_registry_listener globals={add,gone};
static const struct xdg_surface_listener conf={configure};
static const struct xdg_wm_base_listener wm={ping};

int main(void) {
    if (getuid()!=1001 || access("/metrics/session/memory.limit_in_bytes",R_OK) ||
        access("/run/user/wayland-0",W_OK) || !getenv("WLR_BACKENDS") ||
        strcmp(getenv("WLR_BACKENDS"),"headless")) return 2;
    alarm(10);
    struct wl_display *d=wl_display_connect("wayland-0");
    if (!d) err(2,"connect");
    wl_registry_add_listener(wl_display_get_registry(d),&globals,NULL);
    if (wl_display_roundtrip(d)<0 || !compositor || !shm || !base) return 2;
    xdg_wm_base_add_listener(base,&wm,NULL);
    struct wl_surface *s=wl_compositor_create_surface(compositor);
    struct xdg_surface *x=xdg_wm_base_get_xdg_surface(base,s);
    xdg_surface_add_listener(x,&conf,NULL);
    xdg_toplevel_set_title(xdg_surface_get_toplevel(x),"Resize check");
    wl_surface_commit(s);
    while (!configured) if (wl_display_dispatch(d)<0) return 2;
    int fd=memfd_create("resize",MFD_CLOEXEC|MFD_ALLOW_SEALING);
    struct stat st;
    if (fd<0 || fstat(fd,&st) || st.st_nlink || !(fcntl(fd,F_GETFD)&FD_CLOEXEC))
        err(2,"private file");
    if (fcntl(fd,F_ADD_SEALS,F_SEAL_SHRINK)>=0 || fcntl(fd,F_GET_SEALS)>=0)
        errx(2,"unexpected seals");
    enum { W=128, H=96, SIZE=4*W*H };
    if (ftruncate(fd,SIZE)) err(2,"allocate");
    struct wl_shm_pool *pool=wl_shm_create_pool(shm,fd,SIZE);
    struct wl_buffer *b=wl_shm_pool_create_buffer(pool,0,W,H,W*4,WL_SHM_FORMAT_XRGB8888);
    wl_surface_attach(s,b,0,0);
    wl_surface_damage(s,0,0,W,H);
    wl_surface_commit(s);
    if (wl_display_roundtrip(d)<0) return 2;
    usleep(200000);
    if (ftruncate(fd,SIZE/2)) err(2,"resize");
    puts("Unlinked file, CLOEXEC, seals unsupported, backing size halved");
    wl_surface_damage(s,0,0,W,H);
    wl_surface_commit(s);
    int synced=wl_display_roundtrip(d);
    usleep(300000);
    printf("Client after resize %s\n",synced<0 || wl_display_roundtrip(d)<0?"disconnected":"connected");
    wl_display_disconnect(d);
    close(fd);
    return 0;
}
