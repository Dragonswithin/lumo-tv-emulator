// Use a synthetic SHM buffer or one verified local page from web.c on stdin.
// No web content, network access or browser credentials in this client.
// Run inside the offline desktop guest using the release's ARM glibc loader.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <err.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct { unsigned domain; int code; const char *message; } Error;
typedef struct { int x, y, width, height; } Rect;
typedef void (*Signal)(void);
static void *library;
static void *presented;

static void *symbol(const char *name) {
    void *entry = dlsym(library, name);
    if (!entry) errx(2, "%s", dlerror());
    return entry;
}

// Bind exactly the platform ABI in the study's WPE WebKit 2.54.6.
#define API(result, name, ...) result (*name)(__VA_ARGS__) = symbol(#name)

static long long milliseconds(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) err(2, "clock");
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void rendered(void *view, void *buffer, void *unused) {
    (void)view;
    (void)unused;
    presented = buffer;
}

// wayprobe reads the actual compositor output with the cursor excluded. Find
// a translation of the whole page, independent of decoration thickness.
static void check_capture(const uint32_t *pixels, int w, int h) {
    FILE *capture = popen("/usr/local/bin/wayprobe shot -", "r");
    if (!capture) err(6, "wayprobe");
    int width, height;
    if (fscanf(capture, "P6 %d %d 255", &width, &height) != 2 || fgetc(capture) != '\n' ||
        width < w || height < h || width > 1920 || height > 1080)
        errx(6, "Expected a complete labwc RGB capture");
    unsigned char *rgb = malloc(3*w*h), *screen = malloc(3*width*height);
    if (!rgb || !screen) err(6, "RGB");
    if (fread(screen, 3, width*height, capture) != (size_t)width*height || pclose(capture))
        errx(6, "Incomplete labwc capture");
    for (int i = 0; i < w*h; ++i) {
        rgb[3*i] = pixels[i] >> 16;
        rgb[3*i+1] = pixels[i] >> 8;
        rgb[3*i+2] = pixels[i];
    }
    for (int y = 0; y <= height-h; ++y) {
        for (int x = 0; x <= width-w; ++x) {
            unsigned char *at = screen + 3*(y*width+x);
            if (memcmp(at, rgb, 3) ||
                memcmp(at + 3*(h/2*width + w/2), rgb + 3*(h/2*w + w/2), 3))
                continue;
            int row = 0;
            while (row < h && !memcmp(at+3*row*width, rgb+3*row*w, 3*w)) ++row;
            if (row == h) {
                printf("LWE1 labwc=%dx%d offset=%d,%d equal_rgb_bytes=%d\n",
                       width, height, x, y, 3*w*h);
                free(screen);
                free(rgb);
                return;
            }
        }
    }
    errx(6, "Page pixels missing or changed in labwc output");
}

int main(int argc, char **argv) {
    int live = argc == 2 && !strcmp(argv[1], "--lwe");
    int hold = argc > 1 && !live ? atoi(argv[1]) : 0;
    if (argc > 2 || hold < 0 || hold > 30 || getuid() != 1001 || geteuid() != 1001 ||
        !getenv("XDG_RUNTIME_DIR") || !getenv("WAYLAND_DISPLAY"))
        errx(1, "Expected desktop user 1001, private Wayland session and --lwe or hold 0..30 s");
    setvbuf(stdout, NULL, _IOLBF, 0);
    uint32_t *page = NULL;
    if (live) {
        alarm(90);
        page = malloc(1920*1080*4);
        if (!page) err(2, "frame");
        char header[4];
        if (fread(header, 1, 4, stdin) != 4 || memcmp(header, "LWE1", 4) ||
            fread(page, 4, 1920*1080, stdin) != 1920*1080)
            errx(2, "Expected full local 1080p LWE1 frame");
    }
    alarm(30 + hold);
    long long start = milliseconds();
    library = dlopen("libWPEWebKit-2.0.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!library) errx(2, "%s", dlerror());
    API(void *, wpe_display_wayland_new, void);
    API(int, wpe_display_connect, void *, Error **);
    API(void *, wpe_display_wayland_get_wl_shm, void *);
    API(void *, wpe_display_create_toplevel, void *, unsigned);
    API(void, wpe_toplevel_set_title, void *, const char *);
    API(int, wpe_toplevel_resize, void *, int, int);
    API(void *, wpe_view_new, void *);
    API(void *, wpe_view_get_toplevel, void *);
    API(void, wpe_view_set_toplevel, void *, void *);
    API(void, wpe_view_map, void *);
    API(int, wpe_view_get_width, void *);
    API(int, wpe_view_get_height, void *);
    API(void *, wpe_buffer_shm_new, void *, int, int, int, void *, unsigned);
    API(int, wpe_view_render_buffer, void *, void *, const Rect *, unsigned, Error **);
    API(void *, g_bytes_new, const void *, size_t);
    API(void, g_bytes_unref, void *);
    API(void, g_object_unref, void *);
    API(unsigned long, g_signal_connect_data, void *, const char *, Signal, void *, Signal, int);
    API(int, g_main_context_iteration, void *, int);

    Error *error = NULL;
    void *display = wpe_display_wayland_new();
    if (!display || !wpe_display_connect(display, &error))
        errx(3, "Wayland connect: %s", error ? error->message : "no display");
    if (!wpe_display_wayland_get_wl_shm(display)) errx(3, "No wl_shm");
    void *view = wpe_view_new(display);
    if (!view) errx(3, "No WPE view");
    void *top = wpe_view_get_toplevel(view);
    int owned = !top;
    if (!top) {
        top = wpe_display_create_toplevel(display, 1);
        if (!top) errx(3, "No WPE toplevel");
        wpe_view_set_toplevel(view, top);
    }
    wpe_toplevel_set_title(top, live ? "Local reading list" : "WPE shared memory check");
    wpe_toplevel_resize(top, live ? 960 : 640, live ? 540 : 360);
    if (!g_signal_connect_data(view, "buffer-rendered", (Signal)rendered, NULL, NULL, 0))
        errx(3, "Missing WPE render signal");
    wpe_view_map(view);
    // Dispatch the initial xdg configure before attaching any pixels.
    long long until = milliseconds() + 300;
    while (milliseconds() < until) {
        if (!g_main_context_iteration(NULL, 0)) usleep(2000);
    }
    int w = wpe_view_get_width(view), h = wpe_view_get_height(view);
    if (w < 2 || h < 2 || w > 1920 || h > 1080) errx(3, "Unexpected size %dx%d", w, h);
    static const uint32_t colors[] = {0xff224466, 0xff469098, 0xff945940, 0xfffee090};
    size_t bytes = (size_t)w * h * 4;
    uint32_t *pixels = malloc(bytes);
    if (!pixels) err(4, "pixels");
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            pixels[y*w+x] = live ? page[(y*1080/h)*1920 + x*1920/w] :
                                   colors[(x >= w/2) + 2*(y >= h/2)];
    free(page);
    void *data = g_bytes_new(pixels, bytes);
    // WPE_PIXEL_FORMAT_ARGB8888 is zero in WPEPlatform 2.0.
    void *buffer = wpe_buffer_shm_new(display, w, h, 0, data, w*4);
    if (!buffer) errx(4, "No WPE SHM buffer");
    Rect full = {0, 0, w, h};
    printf("wayland wl_shm=1 size=%dx%d bytes=%zu\n", w, h, bytes);
    long long submit = milliseconds();
    if (!wpe_view_render_buffer(view, buffer, &full, 1, &error))
        errx(4, "Wayland SHM render: %s", error ? error->message : "failed");
    while (!presented && milliseconds() - submit < 5000) {
        if (!g_main_context_iteration(NULL, 0)) usleep(2000);
    }
    if (presented != buffer) errx(5, "No matching WPE buffer-rendered signal");
    printf("buffer-rendered=1 submit_ms=%lld total_ms=%lld\n",
           milliseconds() - submit, milliseconds() - start);
    if (live) {
        until = milliseconds() + 250;
        while (milliseconds() < until) {
            if (!g_main_context_iteration(NULL, 0)) usleep(2000);
        }
        check_capture(pixels, w, h);
    }
    free(pixels);
    until = milliseconds() + 1000LL * hold;
    while (milliseconds() < until) {
        if (!g_main_context_iteration(NULL, 0)) usleep(5000);
    }
    g_object_unref(buffer);
    g_bytes_unref(data);
    g_object_unref(view);
    if (owned) g_object_unref(top);
    g_object_unref(display);
    return 0;
}
