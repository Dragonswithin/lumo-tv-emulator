/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Frame edges and interrupts of the display processor: its two picture
 * processors, the panel and, on the M60-D1, the capture input.
 *
 * lumo-media.c calls panel_tick() on its timer. On the M60-D1 it also calls
 * sx7a_panel_access() and sx7a_capture_access() before an access to a
 * register that an edge already due would change. Every call holds the
 * device lock and uses virtual nanoseconds. A status bit stays set until the
 * firmware writes its clear strobe, and panel_pending() turns the bits into
 * inputs of the interrupt controller.
 *
 * With a progressive picture from HDMI 1-4 or the video decoder, processor A
 * follows that input and the panel runs at a period of its own, both from the
 * rasters and the PLL settings that the firmware programs. Every other case,
 * and the SX7B board, uses one 60 Hz clock. The ARM's picture mixer
 * (lumo-blend.h) takes its rate from the panel's period. A plugged cable, a
 * steady clock and a locked picture are separate states (lumo-receiver.h). */
#ifndef LUMO_SX7_PANEL_H
#define LUMO_SX7_PANEL_H

#define PROC_A 0x19300000u
#define PROC_B 0x19380000u
#define PROC_CLEAR 0x7f4
#define PROC_ENABLE 0x7f8
#define PROC_STATUS 0x2ff8

#ifdef LUMO_SX7A_488
#include "lumo-connectors.h"

#include "lumo-frame-stats.h"

static void panel_add(SX7Media *s, uint32_t word, uint32_t n)
{
    sx7_put(s->video, word, 4, sx7_get(s->video, word, 4) + n);
}

/* The display firmware's console is a second UART. Like the first
 * console, the host drains each transmitted byte immediately. The
 * firmware polls bit 26 before each character, even for diagnostics
 * emitted while acquiring a video source. No incoming characters. */
#define SX7A_DISPLAY_UART 0x19e00000u

static inline uint32_t sx7a_console_status(uint32_t control)
{
    return (control & 0xffff) | (1u << 26) | (1u << 22);
}

/* The 488 display processor starts its local
 * initialization before checking for a source. Complete that command on
 * the next media tick, independently of panel timing. No protected
 * input or authentication is modeled. No other bits change. */
#define SX7A_RX_CONTROL 0x19c0001du
#define SX7A_RX_INIT    0x19c00093u
#define SX7A_RX_SENSE   0x19c00360u
#define SX7A_RX_SELECT  0x19c00376u
#define SX7A_HPD_PORT   0x1500e8b8u

#include "lumo-receiver.h"

/* Observe the display CPU's actual hot-plug requests on the shared
 * controller mailbox. Do not consume or acknowledge the command. */
static inline void sx7a_monitor_hpd(SX7Media *s, uint8_t command)
{
    unsigned op = command & ~3u;
    if (op == 0x90 || op == 0xa0) {
        unsigned bit = 1u << (command & 3);
        uint32_t pins = sx7_get(s->video, SX7A_HPD_LINES, 4);
        pins = (pins & ~bit) | (op == 0x90 ? bit : 0) | (bit << 8);
        sx7_put(s->video, SX7A_HPD_LINES, 4, pins);
    }
}

/* Post the latest field of decoded video, if that is the input. */
static bool sx7a_feed_post(SX7Media *s, int64_t now)
{
    if (!sx7a_feed_tick(&s->feed, s->registers, now)) {
        return false;
    }
    sx7a_capture_post(s, s->feed.last);
    return true;
}

static void receiver_tick(SX7Media *s, int64_t now)
{
    uint8_t pins = sx7_get(s->registers, SX7A_RX_SENSE, 1);
    unsigned lines = sx7a_switch_lines(sx7_get(s->video, SX7A_CABLES, 4));
    if ((pins & 15) != lines) {
        sx7_put(s->registers, SX7A_RX_SENSE, 1, (pins & 0xf0) | lines);
    }
    sx7a_receiver(s, lines, now);
    if (sx7_get(s->registers, SX7A_RX_INIT, 1) == 0xc0 &&
        (sx7_get(s->registers, SX7A_RX_CONTROL, 1) & 0x20)) {
        sx7_put(s->registers, SX7A_RX_INIT, 1, 0xc1);
    }
}

/* The SX7A display firmware configures DETN with 0x10015. Its input 30
 * handler reads status[7:0], pulses those bits at control[24:17] and
 * handles frame-synchronous register writes on event 0. Model the three
 * enabled timing events at the panel boundary. Sub-frame timing and the
 * interpretation of bit 16 as a master enable are provisional. */
#define DETN_TIMING  0x19604018u
#define DETN_CONTROL 0x1960401cu
#define DETN_STATUS  0x1960403cu
#define DETN_IRQ 30

static uint8_t detn_enabled(SX7Media *s)
{
    uint32_t ctrl = sx7_get(s->registers, DETN_CONTROL, 4);
    return ctrl & 0x10000 ? ctrl & 0x15 : 0;
}

static void detn_tick(SX7Media *s)
{
    uint32_t timing = sx7_get(s->registers, DETN_TIMING, 4);
    uint8_t events = detn_enabled(s);
    if (events && timing >> 16 && (timing & 0xffff)) {
        uint8_t saved = sx7_get(s->registers, DETN_STATUS, 1);
        sx7_put(s->registers, DETN_STATUS, 1, saved | events);
    }
}
#endif

static void proc_tick(SX7Media *s, uint32_t base)
{
    uint32_t mask = sx7_get(s->registers, base + PROC_ENABLE, 4) >> 8;
    if ((mask & 0x0b) && sx7_get(s->registers, base + 4, 4)) {
        uint8_t saved = sx7_get(s->registers, base + PROC_STATUS, 1);
        sx7_put(s->registers, base + PROC_STATUS, 1, saved | (mask & 0x0b));
    }
}

#ifdef LUMO_SX7A_488
#define PANEL_PLL_FAMILY 0x1500e87bu
#define PANEL_PLL_SELECT 0x1500e892u
#define PANEL_RASTER 0x19a00800u

/* The picture that processor A follows: its latest and coming vertical
 * edge and the raster that times them. */
typedef struct {
    int64_t last, next; /* last is -1 before the first edge */
    uint64_t pixels;
    uint32_t hz;
} SX7Input;

/* Only progressive pictures. Decoded video replaces a cable, which can
 * stay locked in the background. For PC timings at 70 to 75 Hz the stock
 * firmware keeps the line limits of 60 Hz, so its rasters cannot follow. */
static bool sx7a_input(SX7Media *s, SX7Input *in)
{
    if (s->feed.next) {
        in->last = s->feed.last ? s->feed.last : -1;
        in->next = s->feed.next;
        return mpd_raster(s->registers, 0, &in->pixels, &in->hz) && !mpd_interlaced(s->registers, 0);
    }
    const SX7Receiver *rx = &s->capture.rx;
    const SX7Timing *mode = SX7A_MODE(rx->stable);
    if (!rx->stable || !rx->edges || (mode->flags & 1)) {
        return false;
    }
    *in = (SX7Input){rx->last, rx->next, sx7a_period(mode), sx7a_pixel_hz(rx->stable)};
    unsigned rate = in->hz / in->pixels;
    return rate < 70 || rate > 75;
}

/* The duration of one panel line in units of SX7Scan. The stock firmware
 * sends 4,400 pixels per line at 594 MHz for 2160p. For 1080p it sends
 * 2,208, at 297 MHz for 100 and 120 Hz and at 148.5 MHz below that. Zero
 * for anything else, such as a new raster before its clock is selected. */
static uint32_t sx7a_panel_line(SX7Media *s)
{
    uint32_t pixels = (sx7_get(s->registers, PANEL_TIMING, 4) & 65535) + 1;
    unsigned units = sx7a_pixel_units(sx7_get(s->registers, PANEL_PLL_SELECT, 1) >> 3);
    if ((sx7_get(s->registers, PANEL_PLL_FAMILY, 1) & 127) != 98 ||
        pixels != (units == 500 ? 4400 : 2208)) {
        return 0;
    }
    return pixels * units;
}

/* Group 215 uses a 300 MHz reference for processor A. Keep the
 * provisional 60 Hz clock for other setups, including interlaced
 * video, the boot logo and a missing input. */
static bool sx7a_scan_program(SX7Media *s, SX7Input *in, uint64_t *proc, uint64_t *panel)
{
    /* FrcSetMPSource 6 selects the separate HDMI 5 converter. A main
     * receiver can remain locked in the background. Its capture edges
     * continue, but its input period no longer drives the output PLL. */
    if (sx7_get(s->video, SX7A_FRC_SOURCE, 4) == 6 || !sx7a_input(s, in) ||
        !sx7_get(s->registers, PROC_A + 4, 4)) {
        return false;
    }
    uint32_t a = sx7_get(s->registers, PROC_A + 8, 4);
    uint32_t line = sx7a_panel_line(s);
    unsigned rows = (a >> 16) + 1;
    unsigned lines = (sx7_get(s->registers, PANEL_TIMING, 4) >> 16) + 1;
    unsigned scale = line == 4400 * 500 ? 2 : 1;
    /* A film settles near 5,700 rows and 1,400 lines per 1080p frame. The
     * upper limits leave room for a frame of twice that length: with one
     * such frame the firmware moves a new picture into phase. */
    if ((a & 65535) != 2199 || rows < 1080 || rows > 12600 ||
        !line || lines < 1080 * scale || lines > 2900 * scale) {
        return false;
    }
    /* Ratios are programmed as N-1. The film modes can request two
     * panel outputs per processor frame. The totals determine the
     * actual period, including the guest's single-line adjustments. */
    uint32_t from = sx7_get(s->registers, PROC_A + 0x14, 4) >> 8;
    uint32_t to = sx7_get(s->registers, PANEL_RASTER + 0x14, 4) >> 8;
    if ((from & 65535) || (to & 0xfeff)) {
        return false;
    }
    *proc = 2200ULL * rows * 990;
    *panel = (uint64_t)line * lines;
    return true;
}

/* The processor's output interrupt is also the panel PLL's input.
 * The +0x70 registers count whole local lines in an upstream interval.
 * Derive these counts from the two rational periods before rounding to
 * ns, so e.g. a fractional source does not gain or lose a line. Without
 * a `previous` processor period there is no input to count. */
static void sx7a_proc_frame(SX7Media *s, int64_t edge, const SX7Input *in, uint64_t previous)
{
    uint32_t stamp = sx7a_video_stamp(edge);
    if (previous) {
        uint32_t captured = in->pixels * 300000000u / (2200ULL * in->hz);
        uint32_t processed = previous / sx7a_panel_line(s);
        sx7_put(s->registers, PROC_A + 0x70, 4, captured);
        sx7_put(s->registers, PANEL_RASTER + 0x70, 4, processed);
    }
    sx7_put(s->registers, PROC_A + 0x68, 4, stamp);
    sx7_put(s->registers, PROC_A + 0x6c, 4, stamp);
    sx7_put(s->registers, PANEL_RASTER + 0x64, 4, stamp);
    proc_tick(s, PROC_A);
}

#endif

enum { PANEL_EDGE = 1, PROC_EDGE = 2 };

static unsigned panel_frame(SX7Media *s, int64_t now)
{
    unsigned posted = 0;
#ifdef LUMO_SX7A_488
    if (now < s->panel.next && (!s->processor.period || now < s->processor.next)) {
        return 0;
    }
    uint32_t flags = sx7_panel_flags(s->registers);
    uint64_t proc = 0, panel = SX7A_SCAN_60;
    SX7Input in = {0};
    bool running = flags && sx7a_scan_program(s, &in, &proc, &panel);
    int64_t old = s->panel.period ? s->panel.last : -1;
    uint64_t missed = 0;
    int64_t boundary = sx7a_scan_edge(&s->panel, now, panel, &missed);
    if (boundary < 0 && !s->processor.period) {
        return 0;
    }
    if (running) {
        if (!s->processor.period) {
            /* Start on a capture boundary. If the most recent edge
             * already predates a shared stamp, wait for the next. */
            s->processor.next = in.last > old ? in.last : in.next;
            s->processor.period = proc;
        }
        uint64_t previous = s->processor.period;
        uint64_t skipped;
        int64_t edge = sx7a_scan_edge(&s->processor, now, proc, &skipped);
        if (edge >= 0) {
            sx7a_proc_frame(s, edge, &in, skipped ? proc : previous);
            posted = PROC_EDGE;
        }
    } else if (s->processor.period) {
        s->processor = (SX7Scan){0};
        sx7_put(s->registers, PROC_A + 0x70, 4, 0);
        sx7_put(s->registers, PANEL_RASTER + 0x70, 4, 0);
    }
    if (!flags || boundary < 0) {
        return posted;
    }
    if (!running) {
        sx7a_proc_frame(s, boundary, NULL, 0);
    }
    detn_tick(s);
    panel_add(s, PANEL_FRAMES, 1);
    if (missed) {
        panel_add(s, PANEL_SKIPPED, missed);
    }
    sx7_put(s->video, PANEL_TIME_MS, 4, boundary / 1000000);
    /* The next programmed rates for the board monitor, and the exact
     * period for the ARM mixer. */
    sx7_put(s->video, PANEL_RATES, 4, sx7a_scan_rate(s->processor.period));
    sx7_put(s->video, PANEL_RATES + 4, 4, sx7a_scan_rate(s->panel.period));
    __atomic_store_n((uint64_t *)(s->video + PANEL_PERIOD), s->panel.period, __ATOMIC_RELAXED);
    uint32_t stamp = sx7a_video_stamp(boundary);
    sx7_put(s->registers, PANEL_RASTER + 0x68, 4, stamp);
    sx7_put(s->registers, PANEL_RASTER + 0x6c, 4, stamp);
#else
    if (now < s->frame) {
        return 0;
    }
    s->frame = sx7_next_frame(now);
    uint32_t flags = sx7_panel_flags(s->registers);
    if (!flags) {
        return 0;
    }
    proc_tick(s, PROC_A);
#endif
    uint32_t status = sx7_get(s->registers, PANEL_STATUS, 4);
#ifdef LUMO_SX7A_488
    if (status & (flags << 8)) {
        panel_add(s, PANEL_LATCHED, 1);
    }
#endif
    sx7_put(s->registers, PANEL_STATUS, 4, status | (flags << 8));
    proc_tick(s, PROC_B);
    return posted | PANEL_EDGE;
}

static void panel_tick(SX7Media *s, int64_t now)
{
#ifdef LUMO_SX7A_488
    sx7a_feed_post(s, now);
    receiver_tick(s, now);
#endif
    panel_frame(s, now);
}

#ifdef LUMO_SX7A_488
/* A read of a timestamp or status register must include any edge that
 * has already happened. A write at that point must not affect the old
 * edge. Include the interrupt controller's masks and pending registers. */
static bool sx7a_panel_register(uint32_t reg, uint32_t intc)
{
    reg &= ~3u;
    if (reg - (intc + 0x100) < 8 || reg - (intc + 0x120) < 8 ||
        reg == PANEL_CONTROL || reg == PANEL_ENABLE || reg == PANEL_STATUS ||
        reg == PANEL_TIMING || reg == PANEL_RASTER + 0x14 ||
        reg - (PANEL_RASTER + 0x64) < 16 ||
        reg == (PANEL_PLL_FAMILY & ~3u) || reg == (PANEL_PLL_SELECT & ~3u) ||
        reg == DETN_CONTROL || reg == DETN_TIMING || reg == DETN_STATUS ||
        reg == PROC_A + 8 || reg == PROC_A + 0x14 || reg - (PROC_A + 0x64) < 16) {
        return true;
    }
    /* Both processor banks have the same mask and status registers. */
    uint32_t offset = reg - (reg >= PROC_B ? PROC_B : PROC_A);
    return offset == 4 || offset == PROC_ENABLE || offset == PROC_CLEAR || offset == PROC_STATUS;
}

static bool sx7a_panel_access(SX7Media *s, int64_t now)
{
    unsigned edges = panel_frame(s, now);
    if (edges & PANEL_EDGE) {
        panel_add(s, PANEL_MMIO, 1);
    }
    return edges != 0;
}

/* HDMI 1-4 use the display processor's receiver. The same interrupt
 * controller also handles output, but input edges follow the cable
 * clock, or the decoder's field clock (lumo-feed.h). A new capture mask
 * must not enable an edge in the past. */
static bool sx7a_capture_register(uint32_t reg, uint32_t intc)
{
    reg &= ~3u;
    return reg - (intc + 0x100) < 8 || reg - (intc + 0x120) < 8 ||
           reg == SX7A_CAP_ENABLE || reg == SX7A_CAP_CLEAR || reg == SX7A_CAP_STATUS ||
           reg == PROC_A + 0x64 || reg == PROC_A + 0x70 ||
           reg - SX7A_RX_MODE < 16 || reg == (SX7A_RX_SELECT & ~3u) ||
           reg - (SX7A_RX_N & ~3u) <= 4 || reg == (SX7A_RX_FREQ & ~3u) ||
           reg == (SX7A_RX_FS & ~3u) ||
           reg - (SX7A_RX_PACKET & ~3u) <= SX7A_RX_DATA + 16 - (SX7A_RX_PACKET & ~3u) ||
           reg - (SX7A_RX_COUNT & ~3u) <= SX7A_RX_SIZE + 4 - (SX7A_RX_COUNT & ~3u);
}

static bool sx7a_capture_access(SX7Media *s, int64_t now)
{
    const SX7Receiver *rx = &s->capture.rx;
    bool field = s->feed.next && now >= s->feed.next && sx7a_feed_post(s, now);
    if (!(rx->stable && now >= rx->next) && !(rx->acquire && now >= rx->acquire)) {
        return field;
    }
    uint32_t before = rx->sampled_edges;
    uint32_t pins = sx7_get(s->video, SX7A_CABLES, 4);
    /* Recheck all cable conditions before posting. Don't complete a
     * pending initialization command until the normal peripheral poll. */
    sx7a_receiver(s, sx7a_switch_lines(pins), now);
    if (!rx->stable || rx->sampled_edges == before) {
        return field;
    }
    panel_add(s, CAPTURE_MMIO, 1);
    return true;
}

static inline int64_t sx7a_panel_deadline(const SX7Media *s, int64_t now, int64_t wake)
{
    wake = sx7a_earlier(now, wake, sx7a_receiver_deadline(&s->capture.rx));
    wake = sx7a_earlier(now, wake, s->feed.next);
    wake = sx7a_earlier(now, wake, s->panel.next);
    return sx7a_earlier(now, wake, s->processor.next);
}
#endif

static bool panel_ack_register(uint32_t reg)
{
#ifdef LUMO_SX7A_488
    if (reg == DETN_CONTROL || reg == SX7A_CAP_CLEAR) {
        return true;
    }
#endif
    return reg == PANEL_CONTROL || reg == PROC_A + PROC_CLEAR || reg == PROC_B + PROC_CLEAR;
}

static void panel_ack(SX7Media *s, uint32_t reg, uint32_t value)
{
#ifdef LUMO_SX7A_488
    if (reg == SX7A_CAP_CLEAR) {
        uint32_t old = sx7_get(s->registers, SX7A_CAP_STATUS, 4);
        uint32_t next = old & ~((value & 0xff0000) << 8);
        uint32_t mask = sx7a_cap_enabled(s) << 24;
        SX7Receiver *rx = &s->capture.rx;
        if ((old & mask) && !(next & mask) && rx->cleared < rx->posted) {
            ++rx->cleared;
        }
        sx7_put(s->registers, SX7A_CAP_STATUS, 4, next);
        return;
    }
    if (reg == DETN_CONTROL) {
        uint8_t saved = sx7_get(s->registers, DETN_STATUS, 1);
        sx7_put(s->registers, DETN_STATUS, 1, saved & ~(value >> 17));
        return;
    }
#endif
    if (reg == PANEL_CONTROL) {
        uint32_t saved = sx7_get(s->registers, PANEL_STATUS, 4);
        uint32_t next = saved & ~((value >> 16) & 0xff00);
#ifdef LUMO_SX7A_488
        if ((saved & 0xff00) && !(next & 0xff00)) {
            panel_add(s, PANEL_CLEARED, 1);
        }
#endif
        sx7_put(s->registers, PANEL_STATUS, 4, next);
    } else {
        uint32_t addr = reg - PROC_CLEAR + PROC_STATUS;
        sx7_put(s->registers, addr, 1, sx7_get(s->registers, addr, 1) & ~value);
    }
}

/* Clear fields are write strobes, not read/modify/write values. A byte
 * or halfword write must pulse only the addressed little-endian lanes.
 * A capture mask change can expose a previously latched event too. */
static inline bool panel_write(SX7Media *s, uint32_t reg, uint32_t value)
{
#ifdef LUMO_SX7A_488
    unsigned shift = (reg & 3) * 8;
    reg &= ~3u;
    value <<= shift;
    if (reg == SX7A_CAP_ENABLE) {
        return true;
    }
#endif
    if (!panel_ack_register(reg)) {
        return false;
    }
    panel_ack(s, reg, value);
    return true;
}

static uint64_t panel_pending(SX7Media *s)
{
    uint64_t sources = 0;
#ifdef LUMO_SX7A_488
    if ((sx7_get(s->registers, SX7A_CAP_STATUS, 4) >> 24) & sx7a_cap_enabled(s)) {
        sources |= 1ULL << SX7A_CAP_IRQ;
    }
    if (detn_enabled(s) & sx7_get(s->registers, DETN_STATUS, 1)) {
        sources |= 1ULL << DETN_IRQ;
    }
#endif
    if (sx7_get(s->registers, PANEL_STATUS, 4) & 0xff00) {
        sources |= 1ULL << 35;
    }
    if (sx7_get(s->registers, PROC_A + PROC_STATUS, 1)) {
        sources |= 1ULL << 27;
    }
    if (sx7_get(s->registers, PROC_B + PROC_STATUS, 1)) {
        sources |= 1ULL << 31;
    }
    return sources;
}

#endif
