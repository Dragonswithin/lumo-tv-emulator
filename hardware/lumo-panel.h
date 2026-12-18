/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Display-core interrupts with latched status and acknowledge strobes.
 * The video processors and panel have one provisional output clock.
 * Cable presence is independent of clock recovery and video lock. */
#ifndef LUMO_SX7_PANEL_H
#define LUMO_SX7_PANEL_H

#define PROC_A 0x19300000u
#define PROC_B 0x19380000u
#define PROC_CLEAR 0x7f4
#define PROC_ENABLE 0x7f8
#define PROC_STATUS 0x2ff8

#ifdef LUMO_SX7A_488
#include "lumo-connectors.h"

/* Only the display processor writes this part of the host page. Its
 * clock starts independently of the application processor's mixer. */
#define PANEL_FRAMES   0x6260u
#define PANEL_SKIPPED  0x6264u
#define PANEL_MMIO     0x6268u
#define PANEL_TIME_MS  0x626cu
#define PANEL_LATCHED  0x6270u
#define PANEL_CLEARED  0x6274u
#define CAPTURE_MMIO   0x6278u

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

static bool panel_frame(SX7Media *s, int64_t now)
{
    if (now < s->frame) {
        return false;
    }
#ifdef LUMO_SX7A_488
    int64_t due = s->frame;
#endif
    s->frame = sx7_next_frame(now);
    uint32_t flags = sx7_panel_flags(s->registers);
    if (!flags) {
        return false;
    }
#ifdef LUMO_SX7A_488
    detn_tick(s);
    /* Display firmware compares capture and output timestamps to trim
     * vertical timing. Use the display timer's 100 MHz domain pending
     * independent clock measurements. The panel consumes PROC A. */
    /* Latch the boundary itself. The host may poll hundreds of
     * microseconds late, introducing jitter into the driver's trim. */
    int64_t boundary = sx7a_frame_edge(now, 0);
    uint32_t stamp = (uint64_t)boundary / 10;
    panel_add(s, PANEL_FRAMES, 1);
    if (due > 0 && boundary > due) {
        panel_add(s, PANEL_SKIPPED, sx7a_frames_skipped(due, now));
    }
    sx7_put(s->video, PANEL_TIME_MS, 4, boundary / 1000000);
    sx7_put(s->registers, PROC_A + 0x68, 4, stamp);
    sx7_put(s->registers, PROC_A + 0x6c, 4, stamp);
    sx7_put(s->registers, 0x19a00864, 4, stamp);
    sx7_put(s->registers, 0x19a00868, 4, stamp);
    sx7_put(s->registers, 0x19a0086c, 4, stamp);
#endif
    uint32_t status = sx7_get(s->registers, PANEL_STATUS, 4);
#ifdef LUMO_SX7A_488
    if (status & (flags << 8)) {
        panel_add(s, PANEL_LATCHED, 1);
    }
#endif
    sx7_put(s->registers, PANEL_STATUS, 4, status | (flags << 8));
    for (unsigned i = 0; i < 2; i++) {
        uint32_t base = i ? PROC_B : PROC_A;
        uint32_t mask = sx7_get(s->registers, base + PROC_ENABLE, 4) >> 8;
        if ((mask & 0x0b) && sx7_get(s->registers, base + 4, 4)) {
            uint8_t saved = sx7_get(s->registers, base + PROC_STATUS, 1);
            sx7_put(s->registers, base + PROC_STATUS, 1, saved | (mask & 0x0b));
        }
    }
    return true;
}

static void panel_tick(SX7Media *s, int64_t now)
{
#ifdef LUMO_SX7A_488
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
        reg == PANEL_TIMING || reg - 0x19a00864u < 12 ||
        reg == DETN_CONTROL || reg == DETN_TIMING || reg == DETN_STATUS ||
        reg == PROC_A + 0x68 || reg == PROC_A + 0x6c) {
        return true;
    }
    /* Both processor banks have the same mask and status registers. */
    uint32_t offset = reg - (reg >= PROC_B ? PROC_B : PROC_A);
    return offset == 4 || offset == PROC_ENABLE || offset == PROC_CLEAR || offset == PROC_STATUS;
}

static bool sx7a_panel_access(SX7Media *s, int64_t now)
{
    if (!panel_frame(s, now)) {
        return false;
    }
    panel_add(s, PANEL_MMIO, 1);
    return true;
}

/* HDMI 1-4 use the display processor's receiver. The same interrupt
 * controller also handles output, but input edges follow the cable
 * clock. A new capture mask must not enable an edge in the past. */
static bool sx7a_capture_register(uint32_t reg, uint32_t intc)
{
    reg &= ~3u;
    return reg - (intc + 0x100) < 8 || reg - (intc + 0x120) < 8 ||
           reg == SX7A_CAP_ENABLE || reg == SX7A_CAP_CLEAR || reg == SX7A_CAP_STATUS ||
           reg == PROC_A + 0x64 || reg - SX7A_RX_MODE < 16 || reg == (SX7A_RX_SELECT & ~3u) ||
           reg - (SX7A_RX_N & ~3u) <= 4 || reg == (SX7A_RX_FREQ & ~3u) ||
           reg == (SX7A_RX_FS & ~3u) ||
           reg - (SX7A_RX_PACKET & ~3u) <= SX7A_RX_DATA + 16 - (SX7A_RX_PACKET & ~3u) ||
           reg - (SX7A_RX_COUNT & ~3u) <= SX7A_RX_SIZE + 4 - (SX7A_RX_COUNT & ~3u);
}

static bool sx7a_capture_access(SX7Media *s, int64_t now)
{
    const SX7Receiver *rx = &s->capture.rx;
    if (!(rx->stable && now >= rx->next) && !(rx->acquire && now >= rx->acquire)) {
        return false;
    }
    uint32_t before = rx->sampled_edges;
    uint32_t pins = sx7_get(s->video, SX7A_CABLES, 4);
    /* Recheck all cable conditions before posting. Don't complete a
     * pending initialization command until the normal peripheral poll. */
    sx7a_receiver(s, sx7a_switch_lines(pins), now);
    if (!rx->stable || rx->sampled_edges == before) {
        return false;
    }
    panel_add(s, CAPTURE_MMIO, 1);
    return true;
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
