/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The SX7A's HEVC decoder as the AV firmware finds it in shared memory.
 * It is a signal processor of its own, which the firmware calls VDsp, and
 * it shares nothing with the stream decoder but the frame memory.
 *
 * hardware/avd-engine.c calls vdsp_poll() from its main loop. The AV core's
 * side of run control and interrupt is hardware/lumo-vdsp.h. The firmware
 * leaves pointers in the processor's own memory: to a table with one
 * database for each of two tasks, to a message ring and to a word that has
 * to keep changing. A database names an interface block with the command
 * word and the frame memory, and holds queues for the bitstream, for time
 * stamps, for marks in the stream and for finished pictures. Offsets come
 * from the stock firmware's accesses, and all addresses are physical.
 *
 * Commands have no doorbell, so the engine polls while the processor runs.
 * A started task fetches bytes until a frame is due and hands it over in
 * display order. libavcodec keeps the reference frames, so a frame store is
 * busy only from the hand-over until the firmware clears its state word.
 * Every guest address and count is checked before use.
 *
 * The transport processor leaves whole PES packets in the bitstream queue.
 * The firmware sets that up like a plain stream and queues no time stamps,
 * so the decoder has to know a packet header by its start code, which no
 * NAL unit can have, and take the time stamp from there.
 *
 * The end of a picture shows only when the next one starts. A TV therefore
 * leaves the last 6 to 32 KB of a stream unread. Here the bytes are taken at
 * once, but vdsp_reported() keeps the queue's read offset at the last start
 * code until more follows or the firmware drains the stream.
 *
 * A frame is due after its decoding time (struct avd_pace), one after the
 * other for both tasks. A picture's record carries the brightness of an HDR10
 * stream. Not modeled: dynamic HDR metadata (HDR10+ and Dolby Vision), error
 * reports, the starvation count, and input that the hardware demultiplexer
 * queues by itself. */
#ifndef AVD_VDSP_H
#define AVD_VDSP_H

#include "avd-codec.h"
#include "avd-frames.h"
#include "avd-guest.h"
#include "avd-pes.h"
#include "avd-present.h"
#include "avd-timing.h"
#include "lumo-vdsp.h"
#include <sys/mman.h>

#define VDSP_FILE   0x01034000 /* 0x11034000 in the sx7io file */
#define VDSP_BYTES  4096u
#define VDSP_TASKS  2u
#define VDSP_STORES 64u
#define VDSP_CHUNK  65536u
#define VDSP_EMPTY  25u        /* polls without input that end a stream */

/* Pointers in the processor's memory. Each takes two words with sixteen
 * bits apiece, the low half first. */
enum { VDSP_TABLE = 0x800, VDSP_HEARTBEAT = 0x808, VDSP_MESSAGES = 0x840 };

/* The table has a head word and three words for each task. */
enum { TASK_FIRST = 4, TASK_STRIDE = 12 };

/* Task database. INPUT and TIMES point to {write, read, start, end}, with
 * byte offsets and entry numbers. The queues in place are {base, size,
 * read, write} and count entries. */
enum {
    DB_INTERFACE = 0x48, DB_INPUT = 0x4c, DB_TIMES = 0x5c, DB_HARDWARE_INPUT = 0x60,
    DB_MARKS = 0x64, MARK_STRIDE = 0x14, DB_DISPLAY = 0x7c, DB_PICTURES = 0x55c, PICTURE_BYTES_EACH = 0x180,
};

/* Interface block. Two regions for luma and two for CbCr follow each
 * other as {start, size, stride}. */
enum {
    VI_COMMAND = 0x00, VI_STATUS = 0x04, VI_LUMA = 0x24, VI_CHROMA = 0x3c, VI_REGION = 0x0c,
    VI_CONTEXT = 0x54, VI_DISPLAYED = 0x60, VI_EXTRA = 0x64,
};
enum { VDSP_OPEN, VDSP_MODE, VDSP_STOP, VDSP_START, VDSP_NONE = 0xff };
enum { MARK_DRAIN = 0x10, MARK_END = 0x16 };
enum { SAY_DONE = 0x8001, SAY_PICTURE = 0x8002, SAY_END = 0x8006 };

/* Picture descriptor, one for each frame store. */
enum {
    PIC_LUMA = 0x04, PIC_LUMA_STRIDE = 0x08, PIC_CHROMA = 0x0c, PIC_CHROMA_STRIDE = 0x10,
    PIC_WIDTH = 0x1c, PIC_HEIGHT = 0x20, PIC_SHOWN_WIDTH = 0x34, PIC_SHOWN_HEIGHT = 0x38,
    PIC_ASPECT = 0x7c, PIC_COLOR = 0x84, PIC_TIME = 0x88, PIC_TIME_SCALE = 0x9c, PIC_FORM = 0xa0,
    PIC_TYPE = 0xa4, PIC_SIZE = 0xb0, PIC_STATE = 0xc4, PIC_NUMBER = 0xec, PIC_RECORD = 0xf4,
    PIC_TIME_UNITS = 0xf8, PIC_MASTERING = 0x10c, PIC_DYNAMIC = 0x128,
};
enum { STATE_FREE, STATE_QUEUED };

/* Time stamps count at 45 kHz, in the queue as in a descriptor. This one
 * means that a picture has none. The firmware never queues it. */
#define VDSP_UNDATED UINT32_MAX
_Static_assert((uint32_t)(PES_UNDATED >> 1) == VDSP_UNDATED, "a packet without a time stamp");

struct vdsp_store {
    uint32_t luma, chroma, pitch, luma_bytes, chroma_bytes;
    enum avd_samples form;
    unsigned width, height;
};

struct vdsp_task {
    struct codec codec;
    struct pes pes;
    uint32_t base;              /* database */
    bool running, blocked;      /* blocked: a finished frame found no store */
    uint8_t *data;              /* copied from the queue, not yet parsed */
    unsigned have, used, empty;
    uint8_t head[PES_HEAD + 255]; /* a packet header that is not complete */
    unsigned held;
    uint32_t fetched;           /* bytes from the queue since the start command */
    uint32_t next, reported;    /* offsets in the queue: of the next byte, and what the firmware sees */
    uint32_t unit, passed;      /* bytes since the last start code, and the last three of them */
    struct { uint32_t time, bytes; unsigned type; } coded[VDSP_STORES];
    struct vdsp_store stores[VDSP_STORES];
    uint32_t shown;
};

static uint32_t *vdsp_memory;
static struct vdsp_task vdsp_tasks[VDSP_TASKS];
static uint32_t vdsp_runs, vdsp_beats;
static struct avd_pace vdsp_pace;
static unsigned vdsp_working; /* the task whose frame is in work */

static uint32_t vdsp_pointer(unsigned at)
{
    return (__atomic_load_n(vdsp_memory + at / 4, __ATOMIC_ACQUIRE) & 0xffff) |
           __atomic_load_n(vdsp_memory + at / 4 + 1, __ATOMIC_ACQUIRE) << 16;
}

/* Reset clears the memory below the firmware, so look again before every
 * hand-over. */
static bool vdsp_same_run(void)
{
    return __atomic_load_n(page + VDSP_RUNS, __ATOMIC_ACQUIRE) == vdsp_runs;
}

static bool vdsp_room(struct ring *r)
{
    uint32_t at = vdsp_pointer(VDSP_MESSAGES);
    return at && ring_open(r, at) && ring_used(r) + 1 < r->words && vdsp_same_run();
}

static void vdsp_say(struct ring *r, unsigned task, uint32_t what)
{
    put(r->write, (task * TASK_STRIDE + TASK_FIRST) << 24 | what);
    put(r->at, ring_at(r, r->write, 1));
    __atomic_add_fetch(page + VDSP_EVENTS, 1, __ATOMIC_SEQ_CST);
    trace("vdsp: %u says %x\n", task, what);
}

/* Forget the stream but not which frame lies where. */
static void vdsp_halt(struct vdsp_task *t)
{
    t->running = false;
    if (t == &vdsp_tasks[vdsp_working]) {
        vdsp_pace.due = 0;
    }
    t->have = t->used = t->empty = t->held = 0;
    t->fetched = t->next = t->unit = 0;
    t->reported = t->passed = UINT32_MAX;
    pes_reset(&t->pes, true);
    t->pes.left = PES_OPEN; /* a stream without packets is all payload */
    codec_close(&t->codec);
}

/* The firmware clears the database before the interface block when it opens
 * a task again, and a cleared command word reads as VDSP_OPEN. Following the
 * pointer a second time tells the two apart. */
static bool vdsp_command(unsigned id, struct vdsp_task *t, uint32_t interface)
{
    static const uint8_t status[] = {0, 2, 2, 3, 0, 0xff};
    uint32_t op = get(interface + VI_COMMAND);
    struct ring r;
    if (op == VDSP_NONE || get(t->base + DB_INTERFACE) != interface || !get(interface + VI_CONTEXT) ||
        !vdsp_room(&r)) {
        return false;
    }
    trace("vdsp: %u command %u\n", id, op);
    put(interface + VI_COMMAND, VDSP_NONE);
    if (op >= sizeof(status)) {
        return true;
    }
    if (op != VDSP_MODE) {
        vdsp_halt(t);
        /* Marks belong to the stream that ends here. */
        put(t->base + DB_MARKS + 8, get(t->base + DB_MARKS + 12));
    }
    if (op == VDSP_START) {
        t->running = codec_open(&t->codec, AVD_HEVC);
        if (get(t->base + DB_HARDWARE_INPUT)) {
            trace("vdsp: %u input from the demultiplexer is not supported\n", id);
            ledger_refused(PMAN_DECODER, REFUSED_DEMUX_INPUT, id);
        }
    }
    put(interface + VI_STATUS, status[op]);
    vdsp_say(&r, id, SAY_DONE);
    return true;
}

/* Look for the time stamp of the access unit at byte start. It belongs to
 * the first one that starts at or behind its byte. Zero bytes in front of a
 * start code count to that unit in the parser but not in the firmware. */
static void vdsp_time(const struct vdsp_task *t, uint32_t start_byte, uint32_t *time)
{
    uint32_t queue = get(t->base + DB_TIMES), start = get(queue + 8), entries = (get(queue + 12) - start) / 8;
    uint32_t write = get(queue), read = get(queue + 4);
    if (!queue || !guest(start, 8ull * entries) || write >= entries || read >= entries) {
        return;
    }
    while (read != write && (int32_t)(get(start + 8 * read) - start_byte - PES_ZEROS) <= 0) {
        *time = get(start + 8 * read + 4);
        read = (read + 1) % entries;
    }
    put(queue + 4, read);
}

static void vdsp_coded(struct vdsp_task *t, const struct coded_picture *p)
{
    unsigned at = p->number % VDSP_STORES;
    uint32_t start = t->pes.passed;
    uint64_t time;
    pes_pass(&t->pes, p->bytes, &time);
    t->coded[at].bytes = p->bytes;
    t->coded[at].type = p->type;
    t->coded[at].time = time >> 1; /* a packet header counts at 90 kHz */
    vdsp_time(t, start, &t->coded[at].time);
}

/* The read offset for the firmware after `part` more bytes. A unit of more
 * than half the queue is not held back, because its rest needs the room. */
static uint32_t vdsp_reported(struct vdsp_task *t, const uint8_t *bytes, uint32_t part, uint32_t write, uint32_t size)
{
    for (uint32_t i = 0; i < part; i++) {
        t->passed = (t->passed << 8 | bytes[i]) & 0xffffff;
        t->unit = t->passed == 1 ? 3 : t->unit + 1;
    }
    return t->next == write && t->unit <= size / 2 ? (t->next + size - t->unit) % size : t->next;
}

/* Parse up to one picture. Returns false without input. */
static bool vdsp_fetch(struct vdsp_task *t)
{
    struct coded_picture picture;
    bool ready;
    if (t->used == t->have) {
        uint32_t queue = get(t->base + DB_INPUT), start = get(queue + 8), size = get(queue + 12) - start;
        uint32_t write = get(queue), read = get(queue + 4);
        if (read != t->reported) { /* a new stream, or the firmware dropped bytes */
            t->next = read;
            t->unit = 0;
            t->passed = UINT32_MAX;
        }
        t->reported = read;
        read = t->next;
        if (!queue || get(t->base + DB_HARDWARE_INPUT) || !guest(start, size) || write >= size || read >= size ||
            read == write) {
            return false;
        }
        uint32_t part = (write > read ? write : size) - read, room = VDSP_CHUNK - t->held;
        part = part < room ? part : room;
        memcpy(t->data, t->head, t->held);
        memcpy(t->data + t->held, guest(start + read, part), part);
        t->next = (read + part) % size;
        t->reported = vdsp_reported(t, guest(start + read, part), part, write, size);
        put(queue + 4, t->reported);
        t->fetched += part;
        part += t->held;
        uint32_t done = pes_strip(&t->pes, t->data, part, &t->have);
        t->held = part - done;
        memcpy(t->head, t->data + done, t->held);
        memset(t->data + t->have, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        t->used = t->empty = 0;
        if (!t->have) {
            return true;
        }
    }
    int used = codec_feed(&t->codec, t->data + t->used, t->have - t->used, &picture, &ready);
    t->used = used < 0 ? t->have : t->used + used;
    if (used >= 0 && ready) {
        vdsp_coded(t, &picture);
    }
    return true;
}

/* Act on the next mark in the stream once all bytes before it are gone. Its
 * position can count bytes that the firmware discarded itself. An empty
 * queue settles that. */
static bool vdsp_mark(unsigned id, struct vdsp_task *t)
{
    uint32_t queue = t->base + DB_MARKS, size = get(queue + 4), read = get(queue + 8), write = get(queue + 12);
    if (read == write || read >= size || write >= size) {
        return false;
    }
    uint32_t mark = get(queue) + read * MARK_STRIDE;
    if ((int32_t)(t->fetched - get(mark + 4)) < 0 && t->empty++ < VDSP_EMPTY) {
        return false;
    }
    if (get(mark) == MARK_DRAIN) {
        struct coded_picture picture;
        bool ready;
        memset(t->data, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        t->have = t->used = t->held = 0;
        while (codec_feed(&t->codec, t->data, 0, &picture, &ready) >= 0 && ready) {
            vdsp_coded(t, &picture);
        }
        codec_drain(&t->codec);
        if (get(t->base + DB_INPUT)) {
            put(get(t->base + DB_INPUT) + 4, t->reported = t->next);
        }
    } else if (get(mark) == MARK_END) {
        struct ring r;
        if (!vdsp_room(&r)) {
            return false;
        }
        vdsp_say(&r, id, SAY_END);
    }
    put(queue + 8, (read + 1) % size);
    return true;
}

/* Plane n of a pair of regions, or 0 past their end. */
static uint32_t vdsp_plane(uint32_t regions, uint32_t bytes, unsigned n)
{
    for (unsigned i = 0; i < 2; i++, regions += VI_REGION) {
        uint32_t start = get(regions), count = get(regions + 4) / bytes;
        if (n < count) {
            return guest(start + n * bytes, bytes) ? start + n * bytes : 0;
        }
        n -= count;
    }
    return 0;
}

static bool vdsp_apart(uint32_t a, uint32_t a_bytes, uint32_t b, uint32_t b_bytes)
{
    return a + a_bytes <= b || b + b_bytes <= a;
}

/* Choose a frame store for a frame of this shape. The shape sets the size
 * of a store, so after a new resolution a store can reach into one that is
 * still in use. Returns VDSP_STORES when all are busy, or more than that
 * when none can ever hold the frame. */
static unsigned vdsp_choose(const struct vdsp_task *t, uint32_t interface, struct vdsp_store *s)
{
    uint32_t limit = 16 + (get(interface + VI_DISPLAYED) & 0xffff) + (get(interface + VI_EXTRA) & 0xffff);
    uint32_t pictures = t->base + DB_PICTURES + PIC_STATE;
    unsigned n = 0;
    for (; n < limit && n < VDSP_STORES; n++) {
        s->luma = vdsp_plane(interface + VI_LUMA, s->luma_bytes, n);
        s->chroma = vdsp_plane(interface + VI_CHROMA, s->chroma_bytes, n);
        if (!s->luma || !s->chroma) {
            break;
        }
        if (get(pictures + n * PICTURE_BYTES_EACH) != STATE_FREE) {
            continue;
        }
        bool apart = true;
        for (unsigned i = 0; i < VDSP_STORES && apart; i++) {
            const struct vdsp_store *old = &t->stores[i];
            apart = get(pictures + i * PICTURE_BYTES_EACH) == STATE_FREE ||
                    (vdsp_apart(s->luma, s->luma_bytes, old->luma, old->luma_bytes) &&
                     vdsp_apart(s->chroma, s->chroma_bytes, old->chroma, old->chroma_bytes));
        }
        if (apart) {
            return n;
        }
    }
    return n ? VDSP_STORES : VDSP_STORES + 1;
}

/* Pitch in bytes. The stride word's low half is the unit that it is rounded
 * up to. The firmware asks for 128 bytes, or for 4 or 6 KiB when all frames
 * have to have the same pitch. The chip does not go below 256: on the TV,
 * frames 1920 wide had rows of 2048 bytes, or 2560 in ten bits, and 6144
 * when asked for. 512 would fit these as well. The firmware rounds to 256
 * itself where it lays out such frames for a second decoder. */
static uint32_t vdsp_pitch(uint32_t regions, uint32_t row)
{
    uint32_t unit = get(regions + 8) & 0xffff;
    unit = unit && !(unit & 15) ? unit : 128;
    return ((row + unit - 1) / unit * unit + 255) & ~255u;
}

static void vdsp_describe(const struct vdsp_task *t, unsigned n, const AVFrame *f)
{
    static const uint8_t types[] = {[AVD_B] = 3, [AVD_P] = 2, [AVD_I] = 1, [AVD_IDR] = 1};
    const struct vdsp_store *s = &t->stores[n];
    const AVRational rate = t->codec.context->framerate, aspect = f->sample_aspect_ratio;
    uint32_t at = t->base + DB_PICTURES + n * PICTURE_BYTES_EACH, words[PICTURE_BYTES_EACH / 4] = {0};
    unsigned coded = f->pts % VDSP_STORES;
    bool square = aspect.num <= 0 || aspect.den <= 0;
    words[PIC_LUMA / 4] = s->luma;
    words[PIC_CHROMA / 4] = s->chroma;
    words[PIC_LUMA_STRIDE / 4] = words[PIC_CHROMA_STRIDE / 4] = s->pitch;
    words[PIC_WIDTH / 4] = words[PIC_SHOWN_WIDTH / 4] = s->width;
    words[PIC_HEIGHT / 4] = words[PIC_SHOWN_HEIGHT / 4] = s->height;
    words[PIC_ASPECT / 4] = square ? 1 : aspect.num;
    words[PIC_ASPECT / 4 + 1] = square ? 1 : aspect.den;
    words[PIC_COLOR / 4] = (f->colorspace & 255) | (f->color_trc & 255) << 8 | (f->color_primaries & 255) << 16;
    words[PIC_TIME / 4] = t->coded[coded].time;
    words[PIC_TIME_SCALE / 4] = rate.num > 0 && rate.den > 0 ? (uint32_t)rate.num : UINT32_MAX;
    words[PIC_TIME_UNITS / 4] = rate.num > 0 && rate.den > 0 ? (uint32_t)rate.den << 16 | (uint32_t)rate.den >> 16 : 0;
    words[PIC_FORM / 4] = s->form == AVD_PACKED ? 7 << 8 : 3 << 8;
    words[PIC_TYPE / 4] = types[t->coded[coded].type] << 1;
    words[PIC_SIZE / 4] = t->coded[coded].bytes;
    words[PIC_NUMBER / 4] = t->shown;
    words[PIC_RECORD / 4] = s->luma + s->luma_bytes - AVD_RECORD;
    /* A low half of ffff means that a description is absent. The display
     * firmware bends its HDR curve by the most light of the mastering display
     * and of the content, or takes 1000 for both. The order of x and y is
     * that of the content's two values, which the AV firmware names. */
    words[PIC_DYNAMIC / 4] = 0xffff;
    if (!codec_light(f, words + PIC_MASTERING / 4)) {
        words[PIC_MASTERING / 4] = 0xffff;
    }
    for (unsigned i = 0; i < PICTURE_BYTES_EACH / 4; i++) {
        put(at + 4 * i, words[i]);
    }
    put(at + PIC_STATE, STATE_QUEUED);
}

/* Hand over the next frame. Returns false while it has to wait. */
static bool vdsp_show(unsigned id, struct vdsp_task *t, uint32_t interface, const AVFrame *f)
{
    uint32_t queue = t->base + DB_DISPLAY, size = get(queue + 4), read = get(queue + 8), write = get(queue + 12);
    bool packed = f->format == AV_PIX_FMT_YUV420P10LE;
    uint32_t row = packed ? (f->width + 3) / 4 * 5 : f->width, rows = (f->height + 63) & ~63u;
    struct vdsp_store s = {.form = packed ? AVD_PACKED : AVD_ROWS, .width = f->width, .height = f->height};
    struct ring r;
    s.pitch = vdsp_pitch(interface + VI_LUMA, row);
    s.luma_bytes = s.pitch * rows + AVD_RECORD;
    s.chroma_bytes = s.pitch * rows / 2;
    unsigned n = VDSP_STORES + 1;
    if ((packed || f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) && s.pitch <= AVD_PITCH) {
        n = vdsp_choose(t, interface, &s);
    }
    if (n > VDSP_STORES) {
        trace("vdsp: %u cannot store %dx%d, format %d\n", id, f->width, f->height, f->format);
        ledger_refused(PMAN_DECODER, REFUSED_FORMAT, f->format);
        codec_release(&t->codec);
        return true;
    }
    if (n == VDSP_STORES || read >= size || write >= size || (write + 1) % size == read || !vdsp_room(&r)) {
        return false;
    }
    codec_store(f, guest(s.luma, s.luma_bytes), guest(s.chroma, s.chroma_bytes), s.form, s.pitch, rows);
    picture_keep(&(struct picture_source){
        guest(s.luma, s.luma_bytes), guest(s.chroma, s.chroma_bytes), s.form, s.pitch, rows, f->width, f->height,
    });
    t->stores[n] = s;
    vdsp_describe(t, n, f);
    t->shown++;
    codec_release(&t->codec);
    put(get(queue) + 4 * write, t->base + DB_PICTURES + n * PICTURE_BYTES_EACH);
    put(queue + 12, (write + 1) % size);
    vdsp_say(&r, id, SAY_PICTURE);
    return true;
}

static bool vdsp_step(unsigned id, struct vdsp_task *t, uint32_t table)
{
    uint32_t base = get(table + TASK_FIRST + TASK_STRIDE * id);
    uint32_t interface = base && guest(base, DB_PICTURES + VDSP_STORES * PICTURE_BYTES_EACH) ?
                         get(base + DB_INTERFACE) : 0;
    if (base != t->base || !interface) {
        if (t->running) {
            vdsp_halt(t);
        }
        t->base = base;
    }
    if (!interface) {
        return false;
    }
    if (vdsp_command(id, t, interface)) {
        return true;
    }
    if (!t->running) {
        return false;
    }
    const AVFrame *f = codec_output(&t->codec);
    if (!f) {
        if (vdsp_fetch(t) || vdsp_mark(id, t)) {
            return true;
        }
        if (vdsp_working == id && !vdsp_pace.due) {
            avd_pace_idle(&vdsp_pace);
        }
        return false;
    }
    uint64_t now = decoder_now();
    if (vdsp_pace.due && vdsp_working != id) {
        return false;
    }
    vdsp_working = id;
    if (!avd_pace_done(&vdsp_pace, now, f->width, f->height, f->format == AV_PIX_FMT_YUV420P10LE ?
                       AVD_PACE_HEVC10_BLOCKS_S : AVD_PACE_HEVC_BLOCKS_S)) {
        return false;
    }
    bool shown = vdsp_show(id, t, interface, f);
    if (shown) {
        avd_pace_next(&vdsp_pace, now, t->blocked);
    }
    t->blocked = !shown;
    return shown;
}

/* One pass over both tasks. Returns true when there may be more to do. */
static bool vdsp_poll(void)
{
    uint32_t runs = __atomic_load_n(page + VDSP_RUNS, __ATOMIC_ACQUIRE), table;
    bool busy = false;
    if (runs != vdsp_runs) {
        trace("vdsp: %s\n", runs & 1 ? "released" : "stopped");
        for (unsigned i = 0; i < VDSP_TASKS; i++) {
            vdsp_halt(&vdsp_tasks[i]);
            vdsp_tasks[i].base = 0;
        }
        vdsp_runs = runs;
    }
    if (runs & 1) {
        uint32_t beat = vdsp_pointer(VDSP_HEARTBEAT);
        if (beat) {
            put(beat, ++vdsp_beats);
        }
        table = vdsp_pointer(VDSP_TABLE);
        for (unsigned i = 0; table && i < VDSP_TASKS; i++) {
            busy |= vdsp_step(i, &vdsp_tasks[i], table);
        }
    }
    return busy;
}

static bool vdsp_open(int registers)
{
    void *memory = mmap(NULL, VDSP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, registers, VDSP_FILE);
    vdsp_memory = memory;
    for (unsigned i = 0; i < VDSP_TASKS; i++) {
        vdsp_tasks[i].data = malloc(VDSP_CHUNK + AV_INPUT_BUFFER_PADDING_SIZE);
        if (!vdsp_tasks[i].data) {
            return false;
        }
    }
    return memory != MAP_FAILED;
}

#endif
