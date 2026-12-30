// SPDX-License-Identifier: GPL-2.0-or-later
// Private Xvfb guest. cc -O2 damage.c -lX11 -lXdamage -lXfixes -lXtst -o damage
// For one CPU copy set FB to the Xvfb -fbdir file Xvfb_screen0 (24-bit depth).
#define _GNU_SOURCE
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/XWDFile.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xdamage.h>
#include <arpa/inet.h>
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static Display *d;
static Window root;
static int width, height, pitch;
static const char *fb;
static char *layer;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void until(double end)
{
    double left = end - now();
    if (left > 0) usleep((unsigned)(left * 1e6));
}

// Clients can close during enumeration.
static int xerror(Display *display, XErrorEvent *e)
{
    (void)display;
    if (e->error_code != BadWindow)
        errx(2, "X error %d on %d.%d", e->error_code, e->request_code, e->minor_code);
    return 0;
}

static void *property(Window w, const char *key, int bits, unsigned long *n)
{
    Atom type;
    int format;
    unsigned long more, count;
    unsigned char *bytes = NULL;
    if (XGetWindowProperty(d, w, XInternAtom(d, key, False), 0, 4096, False,
                           AnyPropertyType, &type, &format, &count, &more, &bytes) != Success ||
        format != bits || !count) {
        XFree(bytes);
        return NULL;
    }
    if (n) *n = count;
    return bytes;
}

static Window find(const char *match)
{
    unsigned long n = 0;
    Window *clients = property(root, "_NET_CLIENT_LIST", 32, &n), result = None;
    for (unsigned long i = 0; i < n; ++i) {
        Window w = clients[i];
        XWindowAttributes a;
        if (!XGetWindowAttributes(d, w, &a) || a.map_state != IsViewable) continue;
        char *title = property(w, "_NET_WM_NAME", 8, NULL);
        if (!title) title = property(w, "WM_NAME", 8, NULL);
        XClassHint c = {0};
        XGetClassHint(d, w, &c);
        const char *name = c.res_class ? c.res_class : "";
        if (!match) printf("0x%lx %dx%d %s %s\n", w, a.width, a.height, name, title ? title : "");
        else if (strcasestr(name, match) || (title && strcasestr(title, match))) result = w;
        XFree(title);
        XFree(c.res_name);
        XFree(c.res_class);
        if (result) break;
    }
    XFree(clients);
    return result;
}

static void focus(Window w)
{
    XEvent e = {0};
    e.xclient.type = ClientMessage;
    e.xclient.window = w;
    e.xclient.message_type = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
    e.xclient.format = 32;
    e.xclient.data.l[0] = 2;
    XSendEvent(d, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
    XRaiseWindow(d, w);
    XSetInputFocus(d, w, RevertToParent, CurrentTime);
    XSync(d, False);
    usleep(150000);
}

static int visible(void)
{
    for (int i = 1; i < 8; i += 3) {
        XImage *im = XGetImage(d, root, 0, height*i/8, width, 1, AllPlanes, ZPixmap);
        if (!im) errx(2, "No root image");
        int lit = 0;
        for (int x = 0; x < width; ++x) lit |= XGetPixel(im, x, 0) & 0xffffff;
        XDestroyImage(im);
        if (lit) return 1;
    }
    return 0;
}

static void shot(const char *path)
{
    XImage *im = XGetImage(d, root, 0, 0, width, height, AllPlanes, ZPixmap);
    if (!im || im->red_mask != 0xff0000 || im->green_mask != 0xff00 || im->blue_mask != 255)
        errx(2, "Expected a 24-bit truecolor screen");
    FILE *out = !strcmp(path, "-") ? stdout : fopen(path, "wb");
    if (!out) err(2, "open");
    fprintf(out, "P6\n%d %d\n255\n", width, height);
    unsigned char row[3*width];
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            unsigned long rgb = XGetPixel(im, x, y);
            row[3*x] = rgb >> 16; row[3*x+1] = rgb >> 8; row[3*x+2] = rgb;
        }
        if (fwrite(row, 1, sizeof(row), out) != sizeof(row)) err(2, "write");
    }
    if (fclose(out)) err(2, "close");
    XDestroyImage(im);
}

static void setup(void)
{
    layer = malloc((size_t)width*height*4);
    if (!layer) err(2, "layer");
    const char *file = getenv("FB");
    if (!file || !*file) return;
    int fd = open(file, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || st.st_size < sz_XWDheader) err(2, "framebuffer");
    XWDFileHeader *h = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    if (h == MAP_FAILED) err(2, "map");
    close(fd);
    uint64_t offset = ntohl(h->header_size) + (uint64_t)ntohl(h->ncolors) * sz_XWDColor;
    pitch = ntohl(h->bytes_per_line);
    if (ntohl(h->file_version) != 7 || ntohl(h->pixmap_width) != (unsigned)width ||
        ntohl(h->pixmap_height) != (unsigned)height || ntohl(h->bits_per_pixel) != 32 ||
        pitch < 4*width || offset + (uint64_t)pitch*height > (uint64_t)st.st_size)
        errx(2, "Unexpected XWD layout, offset %llu stride %d", (unsigned long long)offset, pitch);
    fb = (char *)h + offset;
}

// Copy only the union of damaged rectangles. Compare until the first differing
// row to exclude empty repaints from the rate. Bytes include all actual copies.
static void copy(int x, int y, int w, int h, int *changed)
{
    if (x < 0 || y < 0 || x+w > width || y+h > height) errx(2, "Bad rectangle");
    XImage *im = fb ? NULL : XGetImage(d, root, x, y, w, h, AllPlanes, ZPixmap);
    if (!fb && (!im || im->bits_per_pixel != 32)) errx(2, "Expected 32-bit pixels");
    const char *src = fb ? fb + y*pitch + 4*x : im->data;
    char *dst = layer + (y*width + x)*4;
    for (int j = 0; j < h; ++j) {
        if (!*changed && memcmp(dst, src, w*4)) *changed = 1;
        memcpy(dst, src, w*4);
        src += fb ? pitch : im->bytes_per_line;
        dst += width*4;
    }
    if (im) XDestroyImage(im);
}

static void run(Window w, const char *op, int ticks)
{
    int event, error, major, minor;
    if (ticks < 1 || ticks > 3000 || !XDamageQueryExtension(d, &event, &error) ||
        !XFixesQueryExtension(d, &event, &error) || !XTestQueryExtension(d, &event, &error, &major, &minor))
        errx(2, "Need 1-3000 ticks, DAMAGE, XFIXES and XTEST");
    setup();
    int drag = !strcmp(op, "drag"), slide = !strcmp(op, "slide");
    int x, y, after, unused;
    Window child;
    XWindowAttributes a;
    XGetWindowAttributes(d, w, &a);
    XTranslateCoordinates(d, w, root, 0, 0, &x, &y, &child);
    unsigned long n = 0;
    long *frame = property(w, "_NET_FRAME_EXTENTS", 32, &n);
    int left = n == 4 ? (int)frame[0] : 0, top = n == 4 ? (int)frame[2] : 0;
    XFree(frame);
    int px = x + a.width/2, py = drag ? y-(top >= 8 ? top/2 : 12) : y+a.height/2;
    if (py < 0 || py >= height || px < 0 || px >= width) errx(2, "Window outside screen");
    XTestFakeMotionEvent(d, DefaultScreen(d), px, py, 0);
    if (drag) XTestFakeButtonEvent(d, 1, True, 0);
    XSync(d, False);
    usleep(150000);
    Damage damage = XDamageCreate(d, root, XDamageReportNonEmpty);
    XserverRegion region = XFixesCreateRegion(d, NULL, 0);
    int changed = 1;
    copy(0, 0, width, height, &changed);
    XDamageSubtract(d, damage, None, None);
    XSync(d, True);
    unsigned long long bytes = 0;
    int frames = 0, paints = 0, rects = 0, peak = 0, travel = 0;
    unsigned *trace = calloc(ticks, sizeof(*trace));
    if (!trace) err(2, "trace");
    clock_t cpu = clock();
    const double start = now();
    double period = getenv("HZ60") ? 1.0/60 : 1.0/30;
    double end = start + period, copying = 0;
    for (int i = 0; i < ticks; ++i) {
        int shift = (x > width/4 ? -1 : 1) * (30 - abs(i%60-30))*6;
        if (slide) XMoveWindow(d, w, x+shift-left, y-top);
        else if (drag) XTestFakeMotionEvent(d, DefaultScreen(d), px+shift, py, 0);
        else {
            XTestFakeButtonEvent(d, 5, True, 0);
            XTestFakeButtonEvent(d, 5, False, 0);
        }
        XFlush(d);
        until(end);
        end = now() + period; // Copy in this period. Never queue catch-up gestures.
        XDamageSubtract(d, damage, None, region);
        int count = 0, total = 0;
        XRectangle *rect = XFixesFetchRegion(d, region, &count);
        double copy_start = now();
        changed = 0;
        for (int j = 0; j < count; ++j) {
            XRectangle r = rect[j];
            copy(r.x, r.y, r.width, r.height, &changed);
            total += r.width*r.height*4;
        }
        copying += now()-copy_start;
        trace[i] = total;
        if (total > peak) peak = total;
        frames += changed; paints += total != 0; rects += count; bytes += total;
        XFree(rect);
        if ((drag || slide) && (i%15 == 0 || i+1 == ticks)) {
            XTranslateCoordinates(d, w, root, 0, 0, &after, &unused, &child);
            if (abs(after-x) > travel) travel = abs(after-x);
        }
    }
    double elapsed = now() - start;
    double helper = (clock()-cpu)/(double)CLOCKS_PER_SEC;
    if (drag) XTestFakeButtonEvent(d, 1, False, 0);
    XSync(d, False);
    printf("%s %dx%d source=%s ticks=%d seconds=%.3f paints=%d frames=%d fps=%.2f rects=%d "
           "bytes=%llu bytes_per_frame=%llu peak=%d dx=%d copy_s=%.3f helper_cpu_s=%.3f\n", op, width, height,
           fb ? "fbdir" : "xgetimage", ticks, elapsed, paints, frames, frames/elapsed, rects,
           bytes, frames ? bytes/frames : 0, peak, travel, copying, helper);
    if (getenv("TRACE")) {
        FILE *out = fopen(getenv("TRACE"), "w");
        if (!out) err(2, "trace");
        for (int i = 0; i < ticks; ++i) fprintf(out, "%d,%u\n", i, trace[i]);
        if (fclose(out)) err(2, "close");
    }
    free(trace);
    if (!frames) errx(1, "No changed frames");
    if ((drag || slide) && !travel) errx(1, "No window movement");
}

int main(int argc, char **argv)
{
    const char *op = argc > 1 ? argv[1] : "";
    int wait = !strcmp(op, "wait"), first = !strcmp(op, "first"), wm = !strcmp(op, "wm");
    int idx = wait ? 3 : 2;
    double start = now(), end = start + (argc > idx ? atoi(argv[idx]) : 30);
    if (!getenv("DISPLAY")) errx(2, "Set the isolated guest DISPLAY");
    while (!(d = XOpenDisplay(NULL))) {
        if (!(wait || first || wm) || now() >= end) errx(1, "No display");
        usleep(50000);
    }
    XSetErrorHandler(xerror);
    root = DefaultRootWindow(d);
    width = DisplayWidth(d, DefaultScreen(d)); height = DisplayHeight(d, DefaultScreen(d));
    if (!strcmp(op, "ready")) printf("%dx%d\n", width, height);
    else if (!strcmp(op, "list")) find(NULL);
    else if (!strcmp(op, "shot") && argc == 3) shot(argv[2]);
    else if (first || wm || (wait && argc >= 3)) {
        for (;;) {
            if (first ? visible() : wm ? property(root, "_NET_SUPPORTING_WM_CHECK", 32, NULL) != NULL
                                        : find(argv[2]) != None) break;
            if (now() >= end) errx(1, "Timeout waiting for %s", wait ? argv[2] : op);
            usleep(50000);
        }
        printf("%s %.3f\n", op, now()-start);
    } else if (argc >= 3) {
        Window w = find(argv[2]);
        if (!w) errx(1, "No client matching %s", argv[2]);
        focus(w);
        if (!strcmp(op, "move") && argc == 7)
            XMoveResizeWindow(d, w, atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), atoi(argv[6]));
        else if (!strcmp(op, "scroll") || !strcmp(op, "drag") || !strcmp(op, "slide"))
            run(w, op, argc >= 4 ? atoi(argv[3]) : 120);
        else if (strcmp(op, "focus")) errx(2, "Unknown action or argument count");
    } else errx(2, "Use ready|list|first|wm|wait|focus|move|shot|scroll|drag|slide");
    XCloseDisplay(d);
    return 0;
}
