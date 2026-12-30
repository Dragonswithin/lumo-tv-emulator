/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The SX7A stream decoder (AVD), an Amphion Malone VPU with its own
 * processor, as a separate host process. sim/decoder.py builds it on
 * demand and runs it in a sandbox next to the CPU engines. The same process
 * and thread serve the chip's two other decoders, which have interfaces of
 * their own: a second processor for HEVC (hardware/avd-vdsp.h) and a block
 * without one for VP9 (hardware/avd-g2.h).
 *
 * Arguments: descriptors of the shared guest RAM, of the 1 MiB sx7video
 * page, of the picture file (hardware/avd-present.h) and of the sx7io
 * register file. hardware/lumo-avd.h in the AV core forwards the boot,
 * doorbell and interrupt registers through AVD_PAGE in the video page. All
 * other traffic is the firmware's own shared-memory interface: a command
 * ring, a message ring and per-stream tables inside the block whose
 * address the firmware supplies at boot. Only the input ring descriptors
 * live elsewhere. The demultiplexer owns them, in the memory of its
 * transport processor (hardware/lumo-tsp.h), and the decoder reads them
 * through a window of its own. Offsets follow the stock AV firmware's
 * accesses. Names follow the mainline Linux Amphion driver, which
 * documents a newer revision of the same interface.
 *
 * Every guest address and length is checked before use. Streams come from
 * the network, so decoding belongs in this process and never in QEMU.
 *
 * One thread serves all streams. A stream has at most one outstanding
 * request: find a header, or decode one picture. Each names the kind of
 * picture that it accepts and passes over the others. After a flush the
 * firmware first asks for an I picture, then for the next I or P picture, so
 * whatever lacks its references is left out. Requests wait for input bytes
 * or a free frame store (hardware/avd-stores.h) and complete in order. A
 * picture of a new size also waits until the firmware has attached memory
 * again. Its driver does so during a request only after a resolution event.
 * libavcodec produces the pixels (hardware/avd-codec.h). H.264 and VP8
 * completion also waits for the decoder and memory bus (hardware/avd-timing.h).
 * The picture table's unverified performance words stay zero. MPEG-2 and
 * MPEG-4 have no timing model. The other two decoders hold back
 * their own pictures. Memory goes through the chip's guard
 * (hardware/avd-guest.h), and work that is left out enters the ledger
 * (hardware/lumo-ledger.h). Encrypted input, JPEG, VC-1, AVS, RealVideo and
 * VP6 are not supported. Their requests stay outstanding, as for a stream
 * with no recognizable start.
 *
 * VP8 (hardware/avd-vp8.h) comes out one picture late, when the next one is
 * decoded or another stream begins, and has no other end. The firmware
 * hears of a hidden picture at that moment, too, without a frame. This was
 * read in the decoder's own program, not measured.
 *
 * The firmware dates pictures itself, by the read pointer that it finds
 * after each one. Input in PES packets carries its own time stamps
 * (hardware/avd-pes.h). The engine writes them to the frame's slot in the
 * user data buffer. Captions and other user data are not extracted. */
#include "avd-codec.h"
#include "avd-fields.h"
#include "avd-frames.h"
#include "avd-g2.h"
#include "avd-guest.h"
#include "avd-pes.h"
#include "avd-present.h"
#include "avd-stores.h"
#include "avd-timing.h"
#include "avd-vdsp.h"
#include "lumo-avd.h"
#include "lumo-clock.h"
#include "lumo-frame-stats.h"
#include "lumo-readback.h"
#include <errno.h>
#include <sys/mman.h>
#include <time.h>

#define PAGE_BYTES (1u << 20)
#define BUS_BYTES (256u << 20)

/* The decoder's window onto the transport processor's memory. The stock
 * firmware subtracts 0x15080000 from a descriptor's bus address. */
#define TSP_WINDOW 0x10000u
#define TSP_BYTES  0x8000u
#define TSP_FILE   0x05090000        /* 0x15090000 in the sx7io file */
#define CHUNK 65536u
#define IDLE_NS 2000000

enum command {
    CMD_PARSE_SEQUENCE = 1, CMD_PARSE_I, CMD_PARSE_IP, CMD_PARSE_ANY, CMD_DECODE,
    CMD_SKIP = 10, CMD_START = 16, CMD_STOP, CMD_ABORT, CMD_RESET_BUFFER,
    CMD_RELEASE_STORE = 21, CMD_ATTACH_MEMORY = 22,
};

/* What a decode command accepts. The firmware has another value, 5, for one
 * of its fast playback modes, taken to mean any picture too. */
enum { DECODE_I = 1, DECODE_ANY = 3, DECODE_IP = 4 };

enum event {
    EV_RESET_DONE = 1, EV_SEQUENCE, EV_PICTURE, EV_DECODED, EV_INPUT_LOW,
    EV_RESIZED = 11, EV_MEMORY = 14, EV_FRAME_READY = 17, EV_BUFFER_RESET = 19,
    EV_START_DONE = 24, EV_STOPPED, EV_ABORTED,
};

/* Offsets in the shared interface block. */
enum {
    IF_COMMANDS = 0x08, IF_MESSAGES = 0x20, IF_IRQ_MASK = 0x38, IF_PITCH = 0x44,
    IF_CONFIG = 0x50, IF_INPUT = 0x6c, IF_SEQUENCES = 0x78, IF_PICTURES = 0x80,
    IF_VERSION = 0xa4, IF_MEMORY = 0xc8, IF_MEMORY_STRIDE = 0x2c,
    IF_SLOTS = 0x14c, IF_SLOTS_STRIDE = 0x0c, /* base, size or 0, slot size */
    SEQUENCE_STRIDE = 0x40, PICTURE_STRIDE = 0x98,
};
/* A frame's slot: the time stamp in two words of its head. */
enum { SLOT_TIME = 0x10, SLOT_HEAD = 0x60 };
#define CONFIG_PES 0x20000000u
#define CONFIG_END 0x80000000u
#define STORE_END  0x666u
#define STORE_SKIPPED 0x100u

enum want { NOTHING, HEADER, PICTURE, DECODING };

struct stream {
    struct codec codec;
    struct pes pes;
    bool open, held, announced, low, ended;
    bool stalled;               /* no more pictures until the stream is flushed or restarted */
    enum want want;
    enum command filter;        /* the parse command that finds the same pictures */
    struct coded_picture next;  /* valid while held */
    struct coded_picture last;  /* VP8: has not come out yet, unless it has no bytes */
    uint64_t ring_bytes, stamp; /* of next, including PES headers */
    struct sequence sequence;
    uint32_t fetch, read;       /* input pointers with their wrap counters; read as last published */
    uint8_t *data;              /* copied from the ring, not yet parsed */
    unsigned have, used;
    uint32_t avc_tail;          /* last four elementary stream bytes */
    bool end_nal, end_bit;      /* the end is in the stream, or was in the configuration at the start */
    struct stores stores;
    unsigned columns, rows;     /* picture size for which memory was attached */
};

static uint32_t *transport;
static uint32_t block;
static uint32_t *picture;
static struct stream streams[AVD_STREAMS];
static Readback *readback;
static struct avd_timing timing = {
    .blocks_s = AVD_BLOCKS_S, .bus_mb_s = AVD_BUS_MB_S, .shared_mb_s = AVD_SHARED_MB_S,
};
static bool av_clock;
static unsigned divisor;
static struct picture_rate shown_rate;

/* Select a time base at boot, before taking any jobs. A standalone
 * process (and an older CPU build) has no AV clock or alarm. */
static uint64_t decoder_now(void)
{
    if (av_clock) {
        uint64_t stamp = __atomic_load_n((uint64_t *)(page + AVD_CLOCK), __ATOMIC_ACQUIRE);
        return stamp ? stamp - 1 : 0;
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return ((uint64_t)now.tv_sec * 1000000000 + now.tv_nsec) / divisor;
}

/* A host-only snapshot at sx7video + 0x8100. Neither guest addresses nor
 * stream contents belong here. See sim/board_counters.py. */
static void report(void)
{
    uint32_t *out = page + 0x100 / 4;
    __atomic_add_fetch(out, 1, __ATOMIC_SEQ_CST);
    out[1] = 0x31545641; /* AVT1 */
    out[2] = av_clock;
    out[3] = timing.count;
    out[4] = timing.blocks_s;
    out[5] = timing.bus_mb_s;
    memcpy(out + 6, &timing.scan_bytes_s, sizeof(uint64_t));
    memcpy(out + 8, &timing.totals, sizeof(timing.totals));
    const uint64_t shared[] = {timing.shared_mb_s, timing.graphics.bytes_s};
    memcpy((uint8_t *)(out + 8) + sizeof(timing.totals), shared, sizeof(shared));
    __atomic_add_fetch(out, 1, __ATOMIC_RELEASE);
}

static void schedule(void)
{
    uint64_t due = av_clock && timing.count ? timing.jobs[0].due : 0;
    __atomic_store_n((uint64_t *)(page + AVD_DEADLINE), due, __ATOMIC_RELEASE);
    report();
}

static void trace_words(unsigned stream, const char *kind, unsigned code, unsigned count, const uint32_t *words)
{
    char line[16 * 9 + 1] = " 0";
    for (unsigned i = 0, at = 0; tracing && i < count && i < 16; i++) {
        at += snprintf(line + at, sizeof(line) - at, " %x", words[i]);
    }
    trace("avd: %u %s %u%s\n", stream, kind, code, line);
}

/* Publish the whole message before its pointer. A masked event is still
 * queued but raises no interrupt. The firmware reads it with the next one. */
static void send(unsigned stream, enum event event, unsigned count, const uint32_t *words)
{
    struct ring r;
    for (int tries = 0; ; tries++) {
        if (!ring_open(&r, block + IF_MESSAGES)) {
            return;
        }
        if (ring_used(&r) + count + 1 < r.words) {
            break;
        }
        if (tries == 100) {
            trace("avd: message ring full, event %u lost\n", event);
            ledger_refused(PMAN_DECODER, REFUSED_EVENT, event);
            return;
        }
        usleep(1000);
    }
    put(r.write, event | count << 16 | stream << 24);
    for (unsigned i = 0; i < count; i++) {
        put(ring_at(&r, r.write, 1 + i), words[i]);
    }
    put(r.at, ring_at(&r, r.write, 1 + count));
    if (get(block + IF_IRQ_MASK + 4 * stream) >> event & 1 || event == EV_RESET_DONE) {
        __atomic_add_fetch(page + AVD_EVENTS, 1, __ATOMIC_SEQ_CST);
    }
    trace_words(stream, "event", event, count, words);
}

/* Input ring: 30 address bits with a 2-bit wrap counter on top, so equal
 * addresses mean empty or full depending on the counters. */
struct input { uint32_t *descriptor, write, start, size; };

static bool input_open(const struct stream *s, struct input *in)
{
    uint32_t at = get(block + IF_INPUT + 4 * (s - streams)) - TSP_WINDOW;
    if (at & 3 || at > TSP_BYTES - 16) {
        return false;
    }
    in->descriptor = transport + at / 4;
    in->write = __atomic_load_n(in->descriptor, __ATOMIC_ACQUIRE);
    in->start = __atomic_load_n(in->descriptor + 2, __ATOMIC_ACQUIRE);
    in->size = __atomic_load_n(in->descriptor + 3, __ATOMIC_ACQUIRE) - in->start;
    return guest(in->start, in->size) && in->size <= 64u << 20 &&
           (in->write & 0x3fffffff) - in->start <= in->size;
}

static void input_consumed(const struct input *in, uint32_t pointer)
{
    __atomic_store_n(in->descriptor + 1, pointer, __ATOMIC_RELEASE);
}

static uint32_t input_add(const struct input *in, uint32_t pointer, uint32_t bytes)
{
    uint32_t wraps = pointer >> 30, offset = (pointer & 0x3fffffff) - in->start + bytes;
    if (offset >= in->size) {
        offset -= in->size;
        wraps++;
    }
    return wraps << 30 | (in->start + offset);
}

/* Copy bytes that may run across the end of the ring. */
static void input_copy(const struct input *in, uint32_t pointer, uint8_t *data, uint32_t bytes)
{
    uint32_t offset = (pointer & 0x3fffffff) - in->start, part = in->size - offset;
    part = part < bytes ? part : bytes;
    if (part) {
        memcpy(data, guest(in->start + offset, part), part);
    }
    if (part < bytes) {
        memcpy(data + part, guest(in->start, bytes - part), bytes - part);
    }
}

static uint32_t input_used(const struct input *in, uint32_t pointer)
{
    uint32_t from = (pointer & 0x3fffffff) - in->start, to = (in->write & 0x3fffffff) - in->start;
    if (from >= in->size || (from == to && !((pointer ^ in->write) >> 30))) {
        return 0;
    }
    return to > from ? to - from : in->size - from + to;
}

/* The decoder alone moves the read pointer, with one exception: after a flush
 * the driver sets both pointers back to the start of the ring, shortly after
 * the decoder has answered. Go on from there. From the old place the decoder
 * would read what is left of the old stream, up to the whole ring, and the
 * player could not send anything until then. */
static void input_follow(struct stream *s, const struct input *in)
{
    uint32_t read = __atomic_load_n(in->descriptor + 1, __ATOMIC_ACQUIRE);
    if (read != s->read) {
        s->read = s->fetch = read;
        s->have = s->used = 0;
        s->avc_tail = UINT32_MAX;
        s->end_nal = false;
    }
}

static bool h264(const struct stream *s)
{
    return s->codec.format == AVD_AVC || s->codec.format == AVD_MVC;
}

static bool vp8(const struct stream *s)
{
    return s->codec.format == AVD_VP8;
}

static void show_last(struct stream *s);

/* The parser can hold the last access unit even after an Annex B
 * end_of_stream NAL (type 11). Recognize the complete marker at the
 * end of the payload, across ring writes and PES headers. It is empty: a
 * player writes a stop bit or, like the stock firmware, zeros behind it.
 * Ignore zero padding. A gap or end_of_sequence (type 10) alone can precede
 * more pictures and must leave the parser running. */
static void avc_tail(struct stream *s)
{
    for (unsigned i = 0; i < s->have; i++) {
        uint8_t byte = s->data[i];
        if (s->avc_tail == 0x0000010b) {
            s->end_nal = byte == 0x80 || !byte;
        } else if (byte) {
            s->end_nal = false;
        }
        s->avc_tail = s->avc_tail << 8 | byte;
    }
}

/* Whether the end of the ring is the end of the stream. The decoder's own
 * program reads an H.264 stream's configuration only when it starts. The
 * firmware sets the bit during a movie, too, and clears it only for another
 * start. So after a flush it still stands there in the next movie. */
static bool stream_ends(const struct stream *s)
{
    return s->end_nal || (h264(s) ? s->end_bit : get(block + IF_CONFIG + 4 * (s - streams)) & CONFIG_END);
}

/* Decode ahead until one picture is known. Returns false without input. */
static bool look_ahead(struct stream *s)
{
    struct input in;
    if (s->held) {
        return true;
    }
    if (!s->open || !input_open(s, &in)) {
        return false;
    }
    input_follow(s, &in);
    while (!s->held) {
        if (s->used == s->have) {
            uint32_t part = input_used(&in, s->fetch);
            part = part < CHUNK ? part : CHUNK;
            if (part) {
                input_copy(&in, s->fetch, s->data, part);
            }
            s->used = 0;
            s->have = part;
            if (s->pes.on) {
                part = pes_strip(&s->pes, s->data, part, &s->have);
            }
            if (part) {
                memset(s->data + s->have, 0, AV_INPUT_BUFFER_PADDING_SIZE);
                s->fetch = input_add(&in, s->fetch, part);
                s->ended = false;
                if (!s->have) {
                    continue; /* nothing but packet headers */
                }
                if (h264(s)) {
                    avc_tail(s);
                }
            } else if (s->ended || vp8(s) || !stream_ends(s)) {
                return false;
            }
        }
        int used = codec_feed(&s->codec, s->data + s->used, s->have - s->used, &s->next, &s->held);
        if (used < 0) {
            return false;
        }
        s->used += used;
        if (s->codec.renewed) {
            s->codec.renewed = false;
            show_last(s);
        }
        /* An H.264 unit returned by flushing the parser is the last
         * picture. Release reordered frames with its timed completion.
         * Some players never issue a further decode to ask for STORE_END. */
        if (!s->have && (!s->held || h264(s))) {
            codec_drain(&s->codec);
            s->ended = true;
            s->fetch = in.write; /* skips the start of a cut packet header */
        }
    }
    if (h264(s)) {
        /* Check every access unit, including a change to another SPS.
         * A parser can know the size even when the host decoder refused
         * the packet. Version zero denotes the ordinary, unnumbered core. */
        const AVCodecParserContext *p = s->codec.parser;
        const AVCodecContext *a = s->codec.context;
        unsigned width = p->coded_width > 0 ? p->coded_width : a->coded_width;
        unsigned height = p->coded_height > 0 ? p->coded_height : a->coded_height;
        enum avd_limit limit = avd_avc_size(width, height, 0);
        if (limit != AVC_FITS) {
            ledger_refused(PMAN_DECODER, REFUSED_AVC_SIZE, width << 16 | (height & 0xffff));
            s->stalled = true;
            /* At 1080 x 1104 the TV gave no event at all. At 2224 x 1088
             * it counted one decode but showed nothing. Model that count
             * as a lost first picture on a width-only refusal. */
            if (limit != AVC_TOO_WIDE || !s->next.sequence || s->columns) {
                s->held = false;
                return false;
            }
            s->next.lost = true;
        }
    }
    s->announced = false;
    s->stamp = PES_UNDATED;
    s->ring_bytes = s->pes.on ? pes_pass(&s->pes, s->next.bytes, &s->stamp) : s->next.bytes;
    if (s->next.sequence) {
        codec_sequence(&s->codec, &s->sequence);
    }
    return true;
}

static unsigned rate_code(unsigned x100)
{
    static const uint16_t rates[] = {2397, 2400, 2500, 2997, 3000, 5000, 5994, 6000};
    for (unsigned i = 0; i < sizeof(rates) / sizeof(*rates); i++) {
        if (x100 + 1 >= rates[i] && x100 <= rates[i] + 1u) {
            return i + 1;
        }
    }
    return 0;
}

/* H.264 table E-1, or the MPEG-2 display shape. 255 selects the explicit
 * ratio in the next two words. */
static unsigned aspect_code(const struct stream *s)
{
    static const uint8_t sar[][2] = {
        {1, 1}, {12, 11}, {10, 11}, {16, 11}, {40, 33}, {24, 11}, {20, 11}, {32, 11},
        {80, 33}, {18, 11}, {15, 11}, {64, 33}, {160, 99}, {4, 3}, {3, 2}, {2, 1},
    };
    const struct sequence *q = &s->sequence;
    if (!q->sar_width || !q->sar_height) {
        return 1;
    }
    if (s->codec.format == AVD_MPEG2) {
        unsigned shape = 100ull * q->width * q->sar_width / ((uint64_t)q->height * q->sar_height);
        return q->sar_width == q->sar_height ? 1 : shape < 150 ? 2 : shape < 200 ? 3 : 4;
    }
    for (unsigned i = 0; i < sizeof(sar) / sizeof(*sar); i++) {
        if (q->sar_width * sar[i][1] == q->sar_height * sar[i][0]) {
            return i + 1;
        }
    }
    return 255;
}

static void write_table(uint32_t pointer, uint32_t stride, unsigned stream, const uint32_t *words, unsigned count)
{
    uint32_t at = get(block + pointer) + stride * stream;
    for (unsigned i = 0; i < count; i++) {
        put(at + 4 * i, words[i]);
    }
}

/* The size of a picture in whole macroblocks. The firmware compares it with
 * the size before and attaches memory again when it differs. */
static bool resized(const struct stream *s)
{
    return s->columns != (s->sequence.width + 15) / 16 || s->rows != (s->sequence.height + 15) / 16;
}

/* Tell the firmware of the held picture. */
static void announce(struct stream *s)
{
    unsigned id = s - streams;
    const struct sequence *q = &s->sequence;
    if (s->next.sequence) {
        bool avc = h264(s);
        uint32_t words[SEQUENCE_STRIDE / 4] = {
            q->references, q->buffers, q->progressive, q->height, q->width, q->sar_width, q->sar_height,
            rate_code(q->rate_x100), vp8(s) ? 0 : aspect_code(s), avc ? q->profile << 8 | q->level : q->profile << 4 | q->level,
            q->coded_height, q->coded_width, 0, 1, avc && !q->progressive, avc && !q->progressive,
        };
        write_table(IF_SEQUENCES, SEQUENCE_STRIDE, id, words, SEQUENCE_STRIDE / 4);
        send(id, EV_SEQUENCE, 0, NULL);
    }
    if (s->want == PICTURE && resized(s)) {
        send(id, EV_RESIZED, 0, NULL);
    }
    send(id, EV_PICTURE, 0, NULL);
    s->announced = true;
}

/* Divide the region that the firmware named into frame stores. It rounds
 * the height up to 16 lines, or 32 for MPEG-2 field pictures, and its frame
 * records must land where avd_layout() leaves room. */
static void attach_memory(struct stream *s)
{
    unsigned id = s - streams;
    uint32_t region = block + IF_MEMORY + IF_MEMORY_STRIDE * id;
    uint32_t base = get(region), size = get(region + 4);
    /* The AVC fixed-pitch setting changes the row length alone. Keep
     * chroma and the firmware record relative to the coded height. */
    struct avd_layout layout = {.bytes = 1};
    bool good = avd_layout(&layout, get(block + IF_PITCH + 4 * id), s->sequence.coded_height,
                           s->codec.format == AVD_MPEG2 ? 32 : 16) &&
                layout.pitch >= s->sequence.coded_width && guest(base, size);
    stores_attach(&s->stores, &layout, base, good ? size : 0);
    if (!s->stores.count) {
        trace("avd: no frame store fits in %08x+%x\n", base, size);
        ledger_refused(PMAN_DECODER, REFUSED_STORES, size);
    }
    s->columns = (s->sequence.width + 15) / 16;
    s->rows = (s->sequence.height + 15) / 16;
}

/* Fill the slot of a frame from a packetized stream. Zero means no time
 * stamp to the firmware. Returns the slot's address, or 0 without one. */
static uint32_t date(const struct stream *s, unsigned store)
{
    uint32_t at = block + IF_SLOTS + IF_SLOTS_STRIDE * (s - streams);
    uint32_t size = get(at + 4), bytes = get(at + 8);
    uint64_t slot = get(at) + (uint64_t)store * bytes;
    if (!s->pes.on || bytes < SLOT_HEAD || (size && size / bytes <= store) ||
        slot & 3 || slot > UINT32_MAX || !guest(slot, SLOT_HEAD)) {
        return 0;
    }
    uint64_t time = s->stores.at[store].time == PES_UNDATED ? 0 : s->stores.at[store].time;
    for (unsigned i = 0; i < SLOT_HEAD; i += 4) {
        put(slot + i, i == SLOT_TIME ? time : i == SLOT_TIME + 4 ? time >> 32 : 0);
    }
    return slot;
}

static void show_frame(struct stream *s, const AVFrame *f)
{
    const struct avd_layout *l = &s->stores.layout;
    unsigned store = stores_show(&s->stores, f->pts);
    if (store < STORES) {
        uint32_t at = stores_luma(&s->stores, store);
        uint8_t *luma = guest(at, l->bytes);
        if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) {
            ledger_refused(PMAN_DECODER, REFUSED_FORMAT, f->format); /* the store keeps its old pixels */
        }
        if (luma) {
            enum avd_samples form = h264(s) ? AVD_ROWS : AVD_TILES;
            codec_store(f, luma, luma + l->chroma, form, l->pitch, l->rows);
            if (h264(s)) {
                readback_show(readback, s - streams, store, guest_physical(at), l->pitch, l->rows);
            }
            picture_keep(&(struct picture_source){
                luma, luma + l->chroma, form, l->pitch, l->rows, f->width, f->height,
            });
        }
        if (h264(s)) {
            timing.totals.ready++;
            report();
        }
        send(s - streams, EV_FRAME_READY, 7, (uint32_t[7]){store, at, l->chroma, [5] = date(s, store)});
    }
}

/* Hand over the frames that are due. Those of VP8 wait for show_last(). */
static void show(struct stream *s)
{
    const AVFrame *f;
    while (!vp8(s) && (f = codec_output(&s->codec))) {
        if (s->held && (uint64_t)f->pts >= s->next.number) {
            return; /* decoded ahead, not yet requested */
        }
        show_frame(s, f);
        codec_release(&s->codec);
    }
}

/* The last picture of a VP8 stream comes out, or the firmware hears that it
 * was a hidden one. That has a number in place of the store. */
static void show_last(struct stream *s)
{
    if (!s->last.bytes) {
        return;
    }
    const AVFrame *f;
    while ((f = codec_output(&s->codec)) && (uint64_t)f->pts < s->last.number) {
        codec_release(&s->codec); /* passed over */
    }
    if (s->last.hidden) {
        unsigned store = stores_show(&s->stores, s->last.number);
        if (store < STORES) {
            s->stores.at[store].state = FREE;
        }
        send(s - streams, EV_FRAME_READY, 7, (uint32_t[7]){STORE_SKIPPED});
    } else if (f && (uint64_t)f->pts == s->last.number) {
        show_frame(s, f);
        codec_release(&s->codec);
    }
    s->last.bytes = 0;
}

/* Return the input behind the held picture, if any, to the writer. The
 * firmware matches its own time stamps by the read pointer that it finds
 * when it hears of the picture. Move it exactly past the picture. Returns
 * the time stamp from the stream. */
static uint64_t leave(struct stream *s)
{
    struct input in;
    uint64_t left = s->held ? s->ring_bytes : 0, time = s->held ? s->stamp : PES_UNDATED;
    if (input_open(s, &in)) {
        while (left) {
            uint32_t part = left < in.size ? left : in.size;
            s->read = input_add(&in, s->read, part);
            left -= part;
        }
        if (s->want == DECODING) {
            timing.totals.remaining = input_used(&in, s->read);
        }
        input_consumed(&in, s->read);
    }
    s->held = false;
    return time;
}

static void finish(struct stream *s, uint32_t store)
{
    unsigned id = s - streams;
    const struct sequence *q = &s->sequence;
    uint32_t luma = store < STORES ? stores_luma(&s->stores, store) : 0;
    /* The coding types of MPEG, as in the HEVC decoder's record. After a flush
     * the firmware throws away all B pictures before the first other one. */
    static const uint8_t types[] = {[AVD_B] = 3, [AVD_P] = 2, [AVD_I] = 1, [AVD_IDR] = 1};
    uint32_t words[PICTURE_STRIDE / 4] = {
        [0] = types[s->next.type], [1] = 3, [3] = luma, [4] = store,
        [5] = !s->next.bottom_first, [6] = s->next.repeat, [7] = q->height, [8] = q->width, [34] = luma,
    };
    write_table(IF_PICTURES, PICTURE_STRIDE, id, words, PICTURE_STRIDE / 4);
    uint64_t time = leave(s);
    if (store < STORES) {
        s->stores.at[store].time = time;
    }
    if (h264(s) || vp8(s)) {
        timing.totals.ends += store == STORE_END;
        timing.totals.skipped += store == STORE_SKIPPED;
        schedule(); /* publish the new deadline and ring count before EV_DECODED */
    }
    s->want = NOTHING;
    send(id, EV_DECODED, 0, NULL);
}

static bool passed_over(const struct stream *s)
{
    return (s->filter == CMD_PARSE_SEQUENCE && !s->next.sequence) || (s->filter == CMD_PARSE_I && !s->next.entry) ||
           (s->filter == CMD_PARSE_IP && s->next.type == AVD_B && !s->next.entry);
}

static void decoded(struct stream *s, unsigned store)
{
    finish(s, store);
    if (s->next.lost) {
        s->stores.at[store].state = FREE;
    }
    show(s);
    if (vp8(s)) {
        show_last(s);
        if (s->next.lost) {
            trace("avd: %u damaged VP8 picture\n", (unsigned)(s - streams));
        } else {
            s->last = s->next;
        }
    }
}

/* An alarm only wakes the worker. Handle commands first, so a flush or
 * reset can still withdraw work before any completion becomes visible. */
static bool complete(void)
{
    if (!timing.count) {
        return false;
    }
    unsigned id = timing.jobs[0].stream, store = timing.jobs[0].store;
    if (!avd_retire(&timing, decoder_now())) {
        return false;
    }
    decoded(&streams[id], store);
    return true;
}

static bool advance(struct stream *s)
{
    if (s->want == NOTHING || s->want == DECODING || (s->stalled && !s->held)) {
        return false;
    }
    /* Host parsing and reconstruction can overlap the modeled work.
     * Waiting for more bytes, an attach or a free store cannot. */
    uint64_t start = decoder_now();
    if (!look_ahead(s)) {
        if (s->stalled) {
            return false;
        }
        if (s->want == PICTURE && s->ended) {
            bool moved = s->read != s->fetch;
            show(s);
            s->read = s->fetch;
            /* MPEG-2 and MPEG-4 got here by observing CONFIG_END, even
             * when it arrived late. Only H.264 can drain on a NAL alone. */
            if (!h264(s) || s->end_bit) {
                finish(s, STORE_END);
                return true;
            }
            /* Without the bit at H.264 start the firmware hears nothing of the
             * end. Its request stays open for whatever comes next, and it
             * finds the ring empty. */
            if (moved) {
                leave(s);
                s->low = false;
            }
        }
        if (!s->low) {
            s->low = true;
            send(s - streams, EV_INPUT_LOW, 0, NULL);
        }
        return false;
    }
    s->low = false;
    if (passed_over(s)) {
        if (h264(s)) {
            timing.totals.filtered++;
            report();
        }
        leave(s);
        show(s);
        return true;
    }
    if (s->want == HEADER) {
        s->want = NOTHING;
        announce(s);
        return true;
    }
    if (resized(s)) {
        if (s->announced) {
            return false; /* until the firmware has attached memory */
        }
        show(s); /* the last frames of the old size */
        announce(s);
        return true;
    }
    unsigned store = stores_take(&s->stores, s->next.number);
    if (store == STORES) {
        return false; /* every store is on screen or waiting for its turn */
    }
    if (!s->announced) {
        announce(s);
    }
    if (h264(s) || vp8(s)) {
        struct avd_work work = {
            .width = s->sequence.coded_width, .height = s->sequence.coded_height,
            .directions = s->next.type == AVD_B ? 2 : s->next.type == AVD_P,
            .rate_x100 = s->sequence.rate_x100,
            .input = s->ring_bytes, .payload = s->next.bytes, .lost = s->next.lost,
            .slow = vp8(s),
        };
        if (!avd_submit(&timing, start, s - streams, store, work)) {
            s->stores.at[store].state = FREE;
            return false;
        }
        s->want = DECODING;
        schedule();
    } else {
        decoded(s, store);
    }
    return true;
}

static void withdraw(struct stream *s)
{
    if (s->want == DECODING) {
        unsigned store = avd_withdraw(&timing, s - streams, decoder_now());
        if (store < STORES) {
            s->stores.at[store].state = FREE;
        }
        s->want = PICTURE;
        schedule();
    }
}

static void cancel(struct stream *s)
{
    withdraw(s);
    s->want = NOTHING;
    s->last.bytes = 0;
    s->held = s->low = s->ended = s->stalled = false;
    s->have = s->used = 0;
    s->avc_tail = UINT32_MAX;
    s->end_nal = false;
    pes_reset(&s->pes, s->pes.on);
    codec_reset(&s->codec);
    stores_cancel(&s->stores);
}

/* A new stream has no memory yet, and no frame of the old one is in use. */
static void forget(struct stream *s)
{
    readback_release(readback, s - streams, UINT32_MAX, 0);
    cancel(s);
    s->stores = (struct stores){0};
    s->sequence = (struct sequence){0};
    s->columns = s->rows = 0;
}

static void attach_input(struct stream *s, bool discard)
{
    struct input in;
    if (input_open(s, &in)) {
        s->read = discard ? in.write : __atomic_load_n(in.descriptor + 1, __ATOMIC_ACQUIRE);
        s->fetch = s->read;
        input_consumed(&in, s->read);
    }
}

static void command(unsigned id, unsigned op, unsigned count, const uint32_t *words)
{
    struct stream *s = &streams[id];
    trace_words(id, "command", op, count, words);
    if (s->want == DECODING && op >= CMD_PARSE_SEQUENCE && op <= CMD_DECODE) {
        return; /* one outstanding picture per stream */
    }
    switch (op) {
    case CMD_START: {
        uint32_t config = get(block + IF_CONFIG + 4 * id);
        forget(s);
        pes_reset(&s->pes, config & CONFIG_PES);
        s->end_bit = config & CONFIG_END;
        s->open = codec_open(&s->codec, config & 255);
        attach_input(s, false);
        if (!s->open) {
            trace("avd: unsupported stream configuration %08x\n", config);
            ledger_refused(PMAN_DECODER, REFUSED_CODEC, config);
        }
        send(id, EV_START_DONE, 0, NULL);
        break;
    }
    case CMD_STOP:
        forget(s);
        codec_close(&s->codec);
        s->open = false;
        send(id, EV_STOPPED, 0, NULL);
        break;
    case CMD_ABORT:
        cancel(s);
        attach_input(s, false);
        send(id, EV_ABORTED, 0, NULL);
        break;
    case CMD_RESET_BUFFER:
        cancel(s);
        attach_input(s, true);
        send(id, EV_BUFFER_RESET, 0, NULL);
        break;
    case CMD_PARSE_SEQUENCE:
    case CMD_PARSE_I:
    case CMD_PARSE_IP:
    case CMD_PARSE_ANY:
        s->want = HEADER;
        s->filter = op;
        break;
    case CMD_DECODE:
        if (h264(s)) {
            timing.totals.requests++;
            report();
        }
        s->want = PICTURE;
        s->filter = words[0] == DECODE_I ? CMD_PARSE_I : words[0] == DECODE_IP ? CMD_PARSE_IP : CMD_PARSE_ANY;
        break;
    case CMD_SKIP:
        if (s->held) {
            withdraw(s);
            finish(s, STORE_SKIPPED);
        }
        break;
    case CMD_ATTACH_MEMORY:
        withdraw(s); /* never retire a store from an earlier layout */
        attach_memory(s);
        /* Frame stores, then macroblock information buffers. The firmware
         * refuses a stream unless the stores exceed its reference frames
         * by four. It only logs the second count, taken to be equal. */
        uint32_t report = s->stores.count | s->stores.count << 16;
        send(id, EV_MEMORY, 1, &report);
        break;
    case CMD_RELEASE_STORE:
        stores_release(&s->stores, words[0], words[1]);
        readback_release(readback, id, words[0], guest_physical(words[1]));
        break;
    default:
        trace("avd: unknown command %u\n", op);
        ledger_refused(PMAN_DECODER, REFUSED_COMMAND, op);
    }
}

static bool commands(void)
{
    struct ring r;
    bool any = false;
    while (ring_open(&r, block + IF_COMMANDS) && r.read != r.write) {
        uint32_t head = get(r.read), words[16] = {0};
        unsigned count = head >> 16 & 255;
        if (count >= 16 || count + 1 > ring_used(&r)) {
            put(r.at + 4, r.write);
            trace("avd: damaged command %08x\n", head);
            ledger_refused(PMAN_DECODER, REFUSED_COMMAND, head);
            return any;
        }
        for (unsigned i = 0; i < count; i++) {
            words[i] = get(ring_at(&r, r.read, 1 + i));
        }
        put(r.at + 4, ring_at(&r, r.read, 1 + count));
        if (head >> 24 < AVD_STREAMS) {
            command(head >> 24, head & 0xffff, count, words);
        }
        any = true;
    }
    return any;
}

/* An address register of the scan-out engine holds either an AV address or,
 * for upper memory, the plain RAM offset. */
static bool scanned_frame(uint32_t address, struct picture_source *frame)
{
    const uint8_t *luma = address ? guest(address, 1) : NULL;
    return luma && picture_find(luma, frame);
}

/* Show the frame that the scan-out engine reads, or one field of it. The
 * caller retries when the words were busy. */
static bool present(uint32_t sequence)
{
    static struct fields fields;
    bool torn;
    uint32_t address = __atomic_load_n(page + AVD_SCAN_LUMA, __ATOMIC_RELAXED);
    uint32_t blank = __atomic_load_n(page + AVD_SCAN_BLANK, __ATOMIC_RELAXED);
    uint32_t field = __atomic_load_n(page + AVD_SCAN_FIELD, __ATOMIC_RELAXED);
    uint32_t period = __atomic_load_n(page + AVD_SCAN_PERIOD, __ATOMIC_RELAXED);
    uint32_t past[3];
    for (unsigned i = 0; i < 3; i++) {
        past[i] = __atomic_load_n(page + AVD_SCAN_PAST + i, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if ((sequence & 1) || __atomic_load_n(page + AVD_SCAN, __ATOMIC_RELAXED) != sequence) {
        return false;
    }
    struct picture_source frame, earlier[3];
    bool known = !blank && scanned_frame(address, &frame) && picture_fits(&frame);
    uint64_t rate = known ? avd_scan_rate(frame.width, frame.height, period, field) : 0;
    if (timing.scan_bytes_s != rate) {
        timing.scan_bytes_s = rate;
        report();
    }
    if (!known) {
        fields = (struct fields){0};
        shown_rate = (struct picture_rate){0};
        if (picture[PICTURE_COLUMNS]) {
            picture_show(picture, NULL, NULL, false);
        }
        return true;
    }
    torn = picture_torn(&shown_rate, &frame, decoder_now());
    if (torn) {
        ledger_refused(PMAN_DECODER, REFUSED_TORN, frame.pitch);
    }
    if (!field) {
        fields = (struct fields){0};
        picture_show(picture, &frame, NULL, torn);
        return true;
    }
    const struct picture_source *before = NULL;
    fields.bottom = field == AVD_FIELD_BOTTOM;
    for (unsigned i = 0; i < 3; i++) {
        bool known = scanned_frame(past[i], &earlier[i]) && picture_alike(&earlier[i], &frame);
        fields.past[i] = known ? &earlier[i] : NULL;
        if (known && !before && earlier[i].luma != frame.luma) {
            before = &earlier[i];
        }
    }
    if (fields.shown != frame.luma) {
        fields.shown = frame.luma;
        fields_frame(&fields, &frame, before);
    } else if (fields.whole) {
        return true; /* the second field of a whole frame adds nothing */
    }
    picture_show(picture, &frame, &fields, torn);
    return true;
}

static uint64_t graphics_bytes(const uint8_t *video)
{
    return __atomic_load_n((const uint64_t *)(video + SX7A_GPU_WRITES), __ATOMIC_RELAXED) +
           __atomic_load_n((const uint64_t *)(video + SX7A_BLIT_BYTES), __ATOMIC_RELAXED);
}

static void boot(uint32_t base, const uint8_t *video)
{
    av_clock = __atomic_load_n((uint64_t *)(page + AVD_CLOCK), __ATOMIC_ACQUIRE) != 0;
    timing.totals.cancelled += timing.count;
    timing.count = 0;
    /* The picture is blanked below. No scan event is required at a halt. */
    timing.scan_bytes_s = 0;
    timing.graphics = (struct avd_graphics){.since = decoder_now(), .bytes = graphics_bytes(video)};
    schedule();
    for (unsigned i = 0; i < AVD_STREAMS; i++) {
        struct stream *s = &streams[i];
        uint8_t *data = s->data;
        codec_close(&s->codec);
        *s = (struct stream){.data = data};
    }
    picture_show(picture, NULL, NULL, false);
    block = base && guest(base, 0x2000) ? base : 0; /* no base before the first start */
    trace("avd: boot %08x\n", base);
    if (block) {
        put(block + IF_VERSION, 0x00010000);
        send(0, EV_RESET_DONE, 0, NULL);
    }
}

static uint32_t decoder_ms(void)
{
    return decoder_now() / 1000000;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        return 2;
    }
    tracing = getenv("LUMO_AVD_TRACE") != NULL;
    divisor = sx7a_clock_divisor();
    ram = mmap(NULL, RAM_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(argv[1]), 0);
    uint8_t *video = mmap(NULL, PAGE_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(argv[2]), 0);
    picture = mmap(NULL, (size_t)PICTURE_MIB << 20, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(argv[3]), 0);
    transport = mmap(NULL, TSP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(argv[4]), TSP_FILE);
    uint8_t *registers = mmap(NULL, BUS_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(argv[4]), 0);
    if (ram == MAP_FAILED || video == MAP_FAILED || registers == MAP_FAILED || (void *)picture == MAP_FAILED ||
        (void *)transport == MAP_FAILED || !vdsp_open(atoi(argv[4])) || !g2_open(atoi(argv[4]))) {
        return 2;
    }
    page = (uint32_t *)(video + AVD_PAGE);
    readback = readback_attach(video);
    pman_attach(registers, video, decoder_ms);
    ledger_attach(video, decoder_ms);
    for (unsigned i = 0; i < AVD_STREAMS; i++) {
        streams[i].data = malloc(CHUNK + AV_INPUT_BUFFER_PADDING_SIZE);
        if (!streams[i].data) {
            return 2;
        }
    }
    av_log_set_level(AV_LOG_QUIET);
    uint32_t epoch = 0, scanned = 0;
    report();
    __atomic_store_n(page + AVD_READY, AVD_V1, __ATOMIC_RELEASE);
    for (;;) {
        /* Sample the doorbell first. Work that arrives later changes it. */
        uint32_t rung = __atomic_load_n(page + AVD_COMMANDS, __ATOMIC_ACQUIRE);
        uint32_t now = __atomic_load_n(page + AVD_EPOCH, __ATOMIC_ACQUIRE);
        bool busy = false;
        if (now != epoch) {
            epoch = now;
            boot(__atomic_load_n(page + AVD_BASE, __ATOMIC_ACQUIRE), video);
        }
        /* The same wake can carry a new scan and a decode command,
         * or release the engine for a queued stream. Account for a
         * published scan before assigning the next picture's budget. */
        uint32_t scan = __atomic_load_n(page + AVD_SCAN, __ATOMIC_ACQUIRE);
        if ((scan != scanned || picture_rests(&shown_rate, decoder_now())) && present(scan)) {
            scanned = scan;
        }
        if (block) {
            if (timing.shared_mb_s && avd_graphics_sample(&timing, decoder_now(), graphics_bytes(video))) {
                report();
            }
            busy = commands();
            if (__atomic_load_n(page + AVD_EPOCH, __ATOMIC_ACQUIRE) != epoch) {
                continue;
            }
            busy |= complete();
            for (unsigned i = 0; i < AVD_STREAMS; i++) {
                busy |= advance(&streams[i]);
            }
        }
        busy |= vdsp_poll();
        busy |= g2_poll();
        if (!busy) {
            /* New input bytes arrive without a doorbell. So do all the
             * commands of the HEVC decoder. */
            bool waiting = vdsp_runs & 1;
            for (unsigned i = 0; i < AVD_STREAMS; i++) {
                waiting |= streams[i].want == PICTURE || streams[i].want == HEADER;
            }
            /* With a core the AV timer rings the doorbell. Otherwise
             * shorten the interruptible wait to our next completion. The
             * other two decoders have no such alarm. */
            uint64_t delay = waiting ? IDLE_NS : 50 * IDLE_NS;
            const uint64_t deadlines[] = {timing.count && !av_clock ? timing.jobs[0].due : 0,
                                          vdsp_pace.due, g2_pace.due};
            for (unsigned i = 0; i < 3; i++) {
                uint64_t current = decoder_now(), due = deadlines[i];
                if (due) {
                    /* A frame that is due can still wait for its store. */
                    uint64_t left = due > current ? (due - current) * divisor : i ? IDLE_NS : 0;
                    delay = left < delay ? left : delay;
                }
            }
            if (!delay) {
                continue;
            }
            struct timespec limit = {0, delay};
            syscall(SYS_futex, page + AVD_COMMANDS, FUTEX_WAIT, rung, &limit, NULL, 0);
        }
    }
}
