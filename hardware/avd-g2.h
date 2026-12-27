/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The SX7A's VP9 decoder, a Hantro G2, as the AV firmware programs it.
 * hardware/avd-engine.c calls g2_poll() from its main loop. The AV core's
 * side of the start bit, the result and the interrupt is hardware/lumo-g2.h.
 *
 * The block has no program of its own. For each frame the firmware parses
 * the headers and sets up registers with the frame's size, its filter and
 * quantizer settings, tables in memory, and the address of its tiles.
 * libavcodec needs the coded frame with its headers instead. The firmware
 * keeps a frame in one piece while the block works on it, so the headers
 * still lie in front of the tiles (hardware/avd-vp9.h). The real block never
 * reads them.
 *
 * libavcodec keeps the reference frames. Finished frames go to the plain
 * rows that the firmware names for the display. The firmware shows a hidden
 * frame later without the block's help, so its pixels are written as well.
 * To get at them, the decoder is asked to show a reference slot that the
 * frame went into, which changes none of its state.
 *
 * Every guest address and size is checked before use. Not modeled: what
 * only the block itself and the firmware's probability update read, which
 * is the tiled reference frames, motion vectors, segment maps and symbol
 * counts, and further ten-bit samples. The frame is reported after the
 * decoding time of struct avd_pace. Register numbers and
 * fields have their meaning in the mainline Linux hantro driver, as far as
 * the stock firmware uses them. */
#ifndef AVD_G2_H
#define AVD_G2_H

#include "avd-codec.h"
#include "avd-guest.h"
#include "avd-present.h"
#include "avd-timing.h"
#include "avd-vp9.h"
#include "lumo-g2.h"
#include <sys/mman.h>

#define G2_FILE    0x01010000  /* G2_BASE in the sx7io file */
#define G2_COUNT   256u        /* registers */
#define G2_VP9     13u         /* decoder mode in OUTPUT[31:27] */
#define G2_IN_ROWS 0x00010000u /* OUTPUT: write plain rows */
#define G2_LONGEST (4u << 20)  /* tiles of a frame, twice the firmware's own limit */

enum {
    G2_OUTPUT = 3, G2_SIZE = 4, G2_FIRST_BIT = 5, G2_LENGTH = 6, G2_SHARPNESS = 11, G2_LEVEL = 14,
    G2_TILES = 169, G2_LUMA = 175, G2_CHROMA = 177,
};

static uint32_t *g2_registers, g2_run;
static struct avd_pace g2_pace;
static uint32_t g2_status; /* to report when the frame in work is due */
static struct codec g2_codec;
static uint8_t *g2_frame; /* headers, tiles and padding */
static struct vp9_history g2_history;

static const AVFrame *g2_feed(int size)
{
    struct coded_picture picture;
    bool ready;
    memset(g2_frame + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    codec_feed(&g2_codec, g2_frame, size, &picture, &ready);
    return codec_output(&g2_codec);
}

/* Write the frame where the firmware wants it. */
static bool g2_store(const uint32_t *r, const struct vp9_expected *e, const AVFrame *f)
{
    uint32_t pitch = (e->columns * 8 + 15) & ~15u, rows = e->rows * 8;
    uint8_t *luma = guest(r[G2_LUMA], (uint64_t)pitch * rows);
    uint8_t *chroma = guest(r[G2_CHROMA], (uint64_t)pitch * rows / 2);
    if (!luma || !chroma || pitch > AVD_PITCH) {
        return false;
    }
    codec_store(f, luma, chroma, AVD_ROWS, pitch, rows);
    picture_keep(&(struct picture_source){luma, chroma, AVD_ROWS, pitch, rows, f->width, f->height});
    return true;
}

static bool g2_decode(const uint32_t *r)
{
    /* The address of the tiles counts sixteen bytes. The rest is in bits. */
    uint32_t skip = r[G2_FIRST_BIT] >> 28, tiles = r[G2_TILES] + skip, bytes = r[G2_LENGTH] - skip;
    const uint8_t *data = NULL;
    if (r[G2_OUTPUT] >> 27 == G2_VP9 && bytes <= G2_LONGEST) {
        data = guest_as(PMAN_READ, tiles, bytes);
    }
    if (!data || (!g2_codec.format && !codec_open(&g2_codec, AVD_VP9))) {
        return false;
    }
    /* Parse a copy that the guest can no longer change. */
    static uint8_t headers[VP9_HEADERS];
    uint32_t have = guest_in_front(tiles, VP9_HEADERS);
    memcpy(headers, data - have, have);
    struct vp9_expected e = {
        r[G2_SIZE] >> 19, r[G2_SIZE] >> 6 & 0x1fff, r[G2_LEVEL] >> 18 & 63, r[G2_SHARPNESS] >> 21 & 7, r[G2_LEVEL] & 255,
    };
    struct vp9_header h;
    unsigned found = vp9_find(headers + have, have, &e, &h);
    if (!found) {
        return false;
    }
    if (!h.fits) {
        trace("g2: the headers differ from the registers\n");
    }
    enum vp9_fault fault = vp9_stock_fault(&g2_history, &h);
    if (fault) {
        ledger_refused(PMAN_DECODER, fault == VP9_WRONG_CONTEXT ? REFUSED_VP9_CONTEXT : REFUSED_VP9_REFERENCE, tiles);
    }
    memcpy(g2_frame, headers + have - found, found);
    memcpy(g2_frame + found, data, bytes);
    const AVFrame *f = g2_feed(found + bytes);
    if (!f && h.hidden && h.refresh) {
        g2_frame[0] = 0x88 | __builtin_ctz(h.refresh);
        f = g2_feed(1);
    }
    bool good = f || (h.hidden && !h.refresh);
    /* The planes of a frame that was given up can have a new owner. */
    if (f && (r[G2_OUTPUT] & G2_IN_ROWS) && __atomic_load_n(page + G2_RUNS, __ATOMIC_ACQUIRE) == g2_run) {
        good = g2_store(r, &e, f);
    }
    while (codec_output(&g2_codec)) {
        codec_release(&g2_codec);
    }
    return good;
}

/* Decode the frame that is due, if any. Returns true after some work. */
static bool g2_poll(void)
{
    uint32_t run = __atomic_load_n(page + G2_RUNS, __ATOMIC_ACQUIRE), r[G2_COUNT];
    if (run == g2_run) {
        uint64_t now = decoder_now();
        if (!g2_pace.due || !avd_pace_done(&g2_pace, now, 0, 0, 0)) {
            return false;
        }
        g2_pace = (struct avd_pace){0}; /* the firmware starts each frame */
        page[G2_STATUS] = g2_status;
        __atomic_store_n(page + G2_DONE, run, __ATOMIC_RELEASE);
        return true;
    }
    g2_run = run;
    g2_pace.due = 0;
    if (run & 1) {
        uint64_t now = decoder_now();
        for (unsigned i = 0; i < G2_COUNT; i++) {
            r[i] = __atomic_load_n(g2_registers + i, __ATOMIC_RELAXED);
        }
        bool good = g2_decode(r);
        trace("g2: run %u tiles %x+%x to %x: %s\n", run, r[G2_TILES], r[G2_LENGTH], r[G2_LUMA], good ? "ready" : "error");
        g2_status = good ? G2_READY : G2_ERROR;
        if (!good) {
            ledger_refused(PMAN_DECODER, REFUSED_VP9, r[G2_OUTPUT]);
        }
        /* The size counts units of eight pixels. */
        avd_pace_done(&g2_pace, now, 8 * (r[G2_SIZE] >> 19), 8 * (r[G2_SIZE] >> 6 & 0x1fff),
                      AVD_PACE_VP9_BLOCKS_S);
    }
    return true;
}

static bool g2_open(int registers)
{
    void *memory = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, registers, G2_FILE);
    g2_registers = memory;
    g2_frame = malloc(VP9_HEADERS + G2_LONGEST + AV_INPUT_BUFFER_PADDING_SIZE);
    if (memory == MAP_FAILED || !g2_frame) {
        return false;
    }
    for (unsigned i = 0; i < sizeof(g2_identity) / sizeof(*g2_identity); i++) {
        __atomic_store_n(g2_registers + g2_identity[i].number, g2_identity[i].value, __ATOMIC_RELAXED);
    }
    return true;
}

#endif
