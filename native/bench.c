/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline M60-D1 hardware exerciser. In place of a guest, a test driver
 * selects a receiver, reads timing and packet registers and routes video.
 * Device models and shared page layouts are the ones the CPU engines use.
 * The library also carries lumo_color() for every kind of session (color.h).
 */
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#define LUMO_SX7A_488 1
#define LUMO_SX7B_DRAW 1
#include "../hardware/lumo-link.h"
#include "../hardware/lumo-ir.h"
#include "../hardware/lumo-clock.h"
#include "../hardware/lumo-source.h"
#include "../hardware/lumo-demo-sink.h"
#include "color.h"
#define PANEL_STATUS 0x19a00358u
#define PANEL_CONTROL 0x19a00134u
#define PANEL_ENABLE 0x19a00130u
#define PANEL_TIMING 0x19a00808u

static uint32_t sx7_get(uint8_t *cells, uint32_t addr, unsigned size)
{
    uint32_t word = 0;
    memcpy(&word, cells + (addr & 0xfffffff), size);
    return word;
}

static void sx7_put(uint8_t *cells, uint32_t addr, unsigned size, uint32_t word)
{
    memcpy(cells + (addr & 0xfffffff), &word, size);
}

#include "../hardware/lumo-feed.h"
#include "../hardware/lumo-banks.h"

typedef struct {
    uint8_t *registers, *video;
    SX7Scan panel, processor;
    SX7Capture capture;
    SX7Feed feed;
    SX7Banks banks[2]; /* the test driver never asks for a change */
} SX7Media;

static uint32_t sx7_panel_flags(uint8_t *regs)
{
    (void)regs;
    return 0;
}

#include "../hardware/lumo-panel.h"
#include "../hardware/lumo-frcx.h"
#include "../hardware/lumo-video.h"
#include "../hardware/lumo-light.h"
#include "../hardware/lumo-amp.h"
#include "../hardware/lumo-amp-report.h"

typedef struct {
    SX7Media display;
    SX7Frcx converter;
    SX7Link *controller;
    SX7Infrared ir;
    SX7Light light;
    SX7Amp amp;
    bool trimmed;
    uint8_t controls[3];
    uint32_t light_input, last_key, ir_edges;
    int64_t last_sample;
} Bench;

/* A synthetic test sink with a stereo SAD. No device serial or vendor block. */
static void sink(SX7Edid *caps)
{
    uint8_t edid[256] = {0};
    const uint8_t cta[] = {SX7A_DEMO_CTA};
    memset(edid + 1, 255, 6);
    edid[126] = 1;
    memcpy(edid + 128, cta, sizeof(cta));
    for (unsigned base = 0; base <= 128; base += 128) {
        for (unsigned i = 0; i < 127; i++) {
            edid[base + 127] -= edid[base + i];
        }
    }
    sx7a_edid(caps, edid);
}

/* Use the same subaddress, repeated START and FIFO path as the CPU
 * board. The bench driver completes a transfer in one virtual tick. */
static bool amp_registers(SX7Amp *a, uint8_t reg, uint8_t *bytes, unsigned count,
                          bool read, int64_t now)
{
    amp_restart(a);
    a->address = AMP_ADDRESS << 1;
    amp_push(a, reg);
    if (!read) {
        for (unsigned i = 0; i < count; ++i) {
            amp_push(a, bytes[i]);
        }
    }
    a->command = AMP_START;
    if (!amp_finish(a, now)) {
        return false;
    }
    if (read) {
        a->address |= 1;
        a->receive = count;
        a->command = AMP_START;
        if (!amp_finish(a, now)) {
            return false;
        }
        for (unsigned i = 0; i < count; ++i) {
            bytes[i] = amp_pop(a);
        }
    }
    a->command = AMP_STOP;
    return amp_finish(a, now);
}

static void amplifier(Bench *b, int64_t now, unsigned level, bool mute)
{
    if (!b->trimmed) {
        uint8_t status;
        if (!amp_registers(&b->amp, 0x1b, &status, 1, true, now) || !(status & 0x40)) {
            return;
        }
        b->trimmed = true;
    }
    uint8_t desired[] = {0, mute ? 3 : 0, level};
    if (memcmp(desired, b->controls, sizeof(desired)) &&
        amp_registers(&b->amp, 5, desired, sizeof(desired), false, now)) {
        amp_registers(&b->amp, 5, b->controls, sizeof(b->controls), true, now);
    }
}

Bench *bench_new(uint8_t *bus, uint8_t *video, SX7Link *link, uint32_t *pattern)
{
    Bench *b = calloc(1, sizeof(*b));
    if (!b) {
        return NULL;
    }
    b->display.registers = bus;
    b->display.video = video;
    b->controller = link;
    b->converter.monitor = pattern;
    b->converter.hdmi_on = true;
    sink(&b->converter.caps);
    for (unsigned i = 0; i < 4; i++) {
        sx7a_report_edid(&link->ddc[i], &b->converter.caps);
        sx7_put(video, SX7A_RX_STEREO(i), 4, b->converter.caps.stereo);
    }
    sx7a_report_edid((SX7DdcReport *)(video + SX7A_FRC_CAPS), &b->converter.caps);
    sx7_put(video, SX7A_HDMI5_DISPLAY, 4, b->converter.caps.flags);
    uint8_t trim = 0;
    if (!amp_registers(&b->amp, 0x1b, &trim, 1, false, 0)) {
        free(b);
        return NULL;
    }
    b->controls[0] = 0x40; /* shutdown until the oscillator trim completes */
    return b;
}

void bench_free(Bench *b)
{
    free(b);
}

static void inspect_input(SX7Media *m)
{
    if (!m->capture.measured) {
        return;
    }
    sx7a_measurement_read(m, SX7A_RX_COUNT, 4);
    sx7a_measurement_read(m, SX7A_RX_SIZE, 8);
    for (unsigned i = 0; i < 2; ++i) {
        if (i && !m->capture.audio.first_edge) {
            break;
        }
        uint8_t type = i ? 0x84 : 0x82;
        sx7_put(m->registers, SX7A_RX_PACKET, 1, sx7a_receiver_write(m, SX7A_RX_PACKET, type));
        unsigned count = i ? 14 : 17;
        for (unsigned j = 0; j < count; ++j) {
            sx7a_packet_read(m, SX7A_RX_DATA + j, 0);
        }
    }
    if (m->capture.audio.first_edge) {
        for (unsigned i = 0; i < 6; i++) {
            sx7a_packet_read(m, SX7A_RX_N + i, 0);
        }
        sx7a_packet_read(m, SX7A_RX_FREQ, 0);
        sx7a_packet_read(m, SX7A_RX_FS, 0);
    }
}

static void ask(SX7Frcx *f, unsigned command, int64_t now)
{
    /* Exercise the real command decoder, including checksum and consumption. */
    unsigned size = command == FRCX_INPUT ? 1 : 0;
    uint8_t *p = f->frame;
    p[0] = FRCX_HEAD;
    p[1]++;
    p[2] = command;
    p[3] = command >> 8;
    p[4] = size + 1;
    p[5] = p[6] = 0;
    p[6 + size] = p[1] + p[2] + p[3] + p[4];
    f->length = 7 + size;
    frcx_execute(f, now);
    if (f->size > FRCX_FIFO) {
        return;
    }
    f->sub = FRCX_SUB_REPLY;
    f->first = 0;
    f->remaining = f->size;
    for (unsigned i = 0; i < f->size; i++) {
        f->rx[i] = frcx_byte(f);
    }
    while (f->remaining) {
        frcx_pop(f);
    }
}

static void inspect_fifth(SX7Frcx *f, uint8_t *video, int64_t now)
{
    frcx_cable(f, (sx7_get(video, SX7A_CABLES, 4) & SX7A_HDMI5_5V) != 0);
    frcx_input(f, sx7_get(video, SX7A_SOURCE(4), 4), now);
    bool edge = sx7a_edge(&f->hdmi, now);
    frcx_status_input(f, sx7_get(video, SX7A_AUDIO_MODE(4), 4), edge);
    if (edge || !f->hdmi.stable) {
        sx7a_report_edges(video, SX7A_HDMI5_EDGES, &f->hdmi);
    }
    if (f->hdmi.stable && !f->sampled) {
        ask(f, FRCX_INPUT, now);
    }
    if (f->hdmi.stable && !(f->hdmi_status & FRCX_STATUS_READ)) {
        ask(f, FRCX_HDMI_STATUS, now);
    }
    sx7_put(video, SX7A_HDMI5_CLOCK, 4, f->hdmi.stable);
    sx7_put(video, SX7A_HDMI5_READ, 4, f->sampled);
    sx7_put(video, SX7A_HDMI5_STATUS, 4, f->hdmi_status);
}

static int light_byte(SX7Light *l, uint8_t *video, uint8_t reg, int value)
{
    l->wire = LIGHT_ADDRESS << 1;
    light_push(l, reg);
    if (value >= 0) {
        light_push(l, value);
    }
    l->command = LIGHT_START;
    if (!light_finish(l, video)) {
        return -1;
    }
    if (value < 0) {
        l->wire |= 1;
        l->receive = 1;
        l->command = LIGHT_START;
        if (!light_finish(l, video)) {
            return -1;
        }
        value = light_pop(l, video);
    }
    l->command = LIGHT_STOP;
    return light_finish(l, video) ? value : -1;
}

static void sensor(Bench *b, int64_t now)
{
    uint8_t *video = b->display.video;
    uint32_t level = sx7_get(video, LIGHT_INPUT, 4);
    if (sx7_get(video, LIGHT_DETACHED, 4)) {
        /* Two clicks can detach and reattach at the same level between
         * ticks. The new sensor must still run its own initialization. */
        b->light = (SX7Light){0};
        b->light_input = 0;
        memset(video + LIGHT_WRITES, 0, LIGHT_DETACHED + 4 - LIGHT_WRITES);
    }
    if (!light_present(level)) {
        b->light = (SX7Light){0};
        b->light_input = 0;
        return;
    }
    if (!b->light.configured) {
        static const uint8_t config[] = {0x42, 0, 10, 0xf0, 0xff};
        for (unsigned i = 0; i < sizeof(config); i++) {
            if (light_byte(&b->light, video, i + 1, config[i]) < 0) {
                return;
            }
        }
    }
    if (b->light_input != level || now - b->last_sample >= 1000000000) {
        int hi = light_byte(&b->light, video, 7, -1);
        int lo = light_byte(&b->light, video, 6, -1);
        b->light_input = (hi < 0 || lo < 0) ? 0 : LIGHT_PRESENT | (unsigned)(hi * 256 + lo);
        b->last_sample = now;
    }
}

void bench_tick(Bench *b, int64_t now, unsigned port, unsigned level, unsigned mute, uint32_t *out)
{
    SX7Media *m = &b->display;
    SX7Link *link = b->controller;
    SX7Frcx *f = &b->converter;
    uint8_t *video = m->video;
    static const unsigned select[] = {2, 0, 1, 3, 255};
    if (now < 0 || port > 4 || level > 255) {
        return;
    }
    link->clock_ticks = (uint64_t)(now / 1000) * 3456 / 25;
    /* The bench drains edges up to the current C52 tick. The full
     * simulator advances this device one CPU interval at a time. */
    for (unsigned i = 0; i < 270; ++i) {
        if (!sx7_ir_tick(&b->ir, link, link->clock_ticks)) {
            break;
        }
        if (b->last_key != b->ir.request) {
            b->last_key = b->ir.request;
            b->ir_edges = 0;
        }
        ++b->ir_edges;
    }
    out[0] = sx7a_keypad_sample(2, link->keypad);
    out[1] = sx7a_keypad_sample(3, link->keypad);
    out[2] = b->ir_edges;
    sensor(b, now);
    out[3] = b->light_input;
    amplifier(b, now, level, mute);
    amp_report(&b->amp, video);
    uint32_t lines = sx7a_switch_lines(sx7_get(video, SX7A_CABLES, 4));
    sx7_put(video, SX7A_DDC_LINES, 4, 0xff0 | lines);
    sx7_put(m->registers, SX7A_RX_SELECT, 1, select[port]);
    receiver_tick(m, now);
    inspect_input(m);
    inspect_fifth(f, video, now);
    f->route = port == 4 ? 6 : 5;
    if (!f->accepted) {
        ++f->blank_requests;
    }
    sx7a_video_tick(f, video, m->registers);
}

/* The private LE test adapter uses the same queue operations on both
 * sides of the sx7wifi mapping. Start and stop only with the CPU down. */
#include "../hardware/lumo-net.h"

void lumo_hci_enable(SX7Net *net, int enabled)
{
    memset(&net->hci, 0, sizeof(net->hci));
    net->hci.enabled = enabled;
}

uint32_t lumo_hci_epoch(SX7Net *net)
{
    return sx7_hci_epoch(&net->hci);
}

unsigned lumo_hci_take(SX7Net *net, uint32_t epoch, uint8_t *dest)
{
    return sx7_hci_get(&net->hci.outgoing, epoch, dest);
}

int lumo_hci_events_read(SX7Net *net)
{
    SX7HciQueue *q = &net->hci.events;
    return __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE) == q->head;
}

int lumo_hci_send(SX7Net *net, uint32_t epoch, const uint8_t *p, unsigned n)
{
    if (n < 2 || n > HCI_PACKET || (p[0] != 2 && p[0] != 4)) {
        return -1;
    }
    return sx7_hci_put(p[0] == 2 ? &net->hci.acl : &net->hci.events, epoch, p[0], p + 1, n - 1);
}
