// SPDX-License-Identifier: GPL-2.0-or-later
// Private headless ARM guest only. Compile with xdg.h and xdg.c from cross.sh.
// Receive exactly the fixed alternating function keys from examples/latency.rs.
// The only output is a batch of CLOCK_MONOTONIC timestamps, never input data.
#define _GNU_SOURCE
#include "xdg.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *shell;
static struct wl_surface *window;
static struct wl_keyboard *keyboard;
static uint64_t received[100];
static unsigned pairs;
static int down, configured;

static void paint(uint32_t colour) {
    enum { W = 320, H = 160, SIZE = W * H * 4 };
    char path[] = "/run/user/latency.XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0 || unlink(path) || ftruncate(fd, SIZE)) exit(2);
    uint32_t *p = mmap(NULL, SIZE, PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) exit(2);
    for (int i = 0; i < W * H; ++i) p[i] = colour;
    munmap(p, SIZE);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, SIZE);
    close(fd);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, W, H, W * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    wl_surface_attach(window, buffer, 0, 0);
    wl_surface_damage(window, 0, 0, W, H);
    wl_surface_commit(window);
}

static void key(void *ctx, struct wl_keyboard *k, uint32_t serial, uint32_t time,
                uint32_t code, uint32_t state) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) exit(2);
    if (pairs >= 100 || code != 64 + pairs % 2 || state != (uint32_t)!down) exit(3);
    down = !down;
    if (down) received[pairs] = (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
    else ++pairs;
}

static void keymap(void *ctx, struct wl_keyboard *k, uint32_t format, int fd, uint32_t size) {
    close(fd);
}
static void enter(void *ctx, struct wl_keyboard *k, uint32_t serial,
                  struct wl_surface *surface, struct wl_array *keys) {
    if (surface != window || keys->size) exit(3);
    paint(0xff1f7858);  // Focus confirmed. The window stays static during the measurement.
}
static void leave(void *ctx, struct wl_keyboard *k, uint32_t serial, struct wl_surface *surface) {
    if (down || pairs) exit(3);
}
static void modifiers(void *ctx, struct wl_keyboard *k, uint32_t serial,
                      uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {}
static const struct wl_keyboard_listener keys = {
    .keymap = keymap, .enter = enter, .leave = leave, .key = key, .modifiers = modifiers
};

static void capabilities(void *ctx, struct wl_seat *seat, uint32_t caps) {
    if (!keyboard && (caps & WL_SEAT_CAPABILITY_KEYBOARD)) {
        keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(keyboard, &keys, NULL);
    }
}
static const struct wl_seat_listener devices = {.capabilities = capabilities};

static void add(void *ctx, struct wl_registry *r, uint32_t id, const char *name, uint32_t version) {
    if (!strcmp(name, "wl_compositor")) compositor = wl_registry_bind(r, id, &wl_compositor_interface, 1);
    if (!strcmp(name, "wl_shm")) shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    if (!strcmp(name, "xdg_wm_base")) shell = wl_registry_bind(r, id, &xdg_wm_base_interface, 1);
    if (!strcmp(name, "wl_seat"))
        wl_seat_add_listener(wl_registry_bind(r, id, &wl_seat_interface, 1), &devices, NULL);
}
static void gone(void *ctx, struct wl_registry *r, uint32_t id) {}
static void configure(void *ctx, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    if (!configured) paint(0xff17334c);
    configured = 1;
}
static void ping(void *ctx, struct xdg_wm_base *base, uint32_t serial) {
    xdg_wm_base_pong(base, serial);
}
static const struct wl_registry_listener globals = {add, gone};
static const struct xdg_surface_listener configuration = {configure};
static const struct xdg_wm_base_listener wm = {ping};

int main(void) {
    if (getuid() != 7349 || !getenv("WLR_BACKENDS") || strcmp(getenv("WLR_BACKENDS"), "headless") ||
        !getenv("XDG_RUNTIME_DIR") || strcmp(getenv("XDG_RUNTIME_DIR"), "/run/user")) return 2;
    alarm(60);
    struct wl_display *d = wl_display_connect("wayland-0");
    if (!d) return 2;
    wl_registry_add_listener(wl_display_get_registry(d), &globals, NULL);
    if (wl_display_roundtrip(d) < 0 || !compositor || !shm || !shell) return 2;
    xdg_wm_base_add_listener(shell, &wm, NULL);
    window = wl_compositor_create_surface(compositor);
    struct xdg_surface *s = xdg_wm_base_get_xdg_surface(shell, window);
    xdg_surface_add_listener(s, &configuration, NULL);
    xdg_toplevel_set_title(xdg_surface_get_toplevel(s), "Latency sample");
    wl_surface_commit(window);
    while (pairs < 100)
        if (wl_display_dispatch(d) < 0) return 2;
    return write(1, received, sizeof received) == sizeof received ? 0 : 2;
}
