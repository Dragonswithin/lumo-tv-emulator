/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional software model of a low-delay HEVC engine and a full 10-bit
 * video plane. This is a lab protocol. No SX7 register layout is implied. */
#define _DEFAULT_SOURCE
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

enum {
    WIDTH = 3840, HEIGHT = 2160, SLOTS = 8, HEADER = 4096,
    INPUT = 2 * 1024 * 1024, BASE = 0x0c100000, FPS = 24,
    PLANAR = WIDTH * HEIGHT * 3, PREVIEW = WIDTH * HEIGHT / 4,
    MAGIC = 0x31444855, /* UHD1 */
};

struct request {
    uint32_t bytes, frame, reset, reserved;
};

struct control {
    _Atomic uint32_t magic;
    uint32_t limit;
    _Atomic uint32_t submitted, completed, failed;
    uint32_t overlay[2], reserved[9];
    struct request packet[SLOTS];
};

/* Private to the emulated display. Every latched image retains its actual
 * decoded Y, Cb, Cr planes. Only the desktop preview is reduced to SDR. */
struct surface {
    _Atomic uint32_t serial;
    uint32_t frame, max_cll, max_fall, peak, black, reserved[10];
    uint8_t pixels[PLANAR];
    uint32_t preview[PREVIEW / 4];
};

_Static_assert(offsetof(struct control, packet) == 64, "control ABI");
_Static_assert(offsetof(struct surface, pixels) == 64, "surface ABI");
_Static_assert(sizeof(struct surface) == 64 + PLANAR + PREVIEW, "surface stride");

/* BT.2100 PQ EOTF followed by an approximate display curve for the
 * desktop. This path is independent of the 10-bit measurement plane. */
static uint8_t lookup[1024];

static void build_table(void)
{
    for (int i = 0; i < 1024; ++i) {
        double code = fmin(1.0, fmax(0.0, (i - 64) / 876.0));
        double v = pow(code, 32.0 / 2523);
        double light = 10000 * pow(fmax(v - 3424.0 / 4096, 0) /
                                   (2413.0 / 128 - 2392.0 / 128 * v), 16384.0 / 2610);
        lookup[i] = (uint8_t)lrint(255 * pow(light / (light + 58), 1 / 2.2));
    }
}

static inline uint32_t channel(int value)
{
    return lookup[value < 0 ? 0 : value > 1023 ? 1023 : value];
}

static void preview(struct surface *s)
{
    const uint16_t *y = (const uint16_t *)s->pixels;
    const uint16_t *u = y + WIDTH * HEIGHT;
    const uint16_t *v = u + WIDTH * HEIGHT / 4;
    uint32_t *dest = s->preview;
    /* Limited-range BT.2020 non-constant luminance. Sample a 960 x 540
     * view of this frame, never touching the full-resolution planes. */
    for (int row = 2; row < HEIGHT; row += 4) {
        for (int x = 2; x < WIDTH; x += 4) {
            int l = y[row * WIDTH + x], offset = (row / 2) * (WIDTH / 2) + x / 2;
            int cb = u[offset] - 512, cr = v[offset] - 512;
            uint32_t r = channel(l + (1476 * cr >> 10));
            uint32_t g = channel(l - ((165 * cb + 572 * cr) >> 10));
            uint32_t b = channel(l + (1884 * cb >> 10));
            *dest++ = 0xff000000u | (r << 16) | (g << 8) | b;
        }
    }
}

static int valid_hdr(const AVFrame *f, struct surface *s)
{
    if (f->format != AV_PIX_FMT_YUV420P10LE || f->width != WIDTH || f->height != HEIGHT ||
        f->color_range != AVCOL_RANGE_MPEG || f->colorspace != AVCOL_SPC_BT2020_NCL ||
        f->color_trc != AVCOL_TRC_SMPTE2084 || f->color_primaries != AVCOL_PRI_BT2020 ||
        (f->flags & (AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_CORRUPT)) || f->decode_error_flags)
        return 0;
    const AVFrameSideData *md = av_frame_get_side_data(f, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
    const AVFrameSideData *cll = av_frame_get_side_data(f, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
    if (!md || !cll || md->size < sizeof(AVMasteringDisplayMetadata) ||
        cll->size < sizeof(AVContentLightMetadata))
        return 0;
    const AVMasteringDisplayMetadata *m = (const void *)md->data;
    const AVContentLightMetadata *c = (const void *)cll->data;
    if (!m->has_primaries || !m->has_luminance || m->max_luminance.den <= 0 ||
        m->min_luminance.den <= 0 || av_q2d(m->min_luminance) < 0 ||
        !(av_q2d(m->max_luminance) > av_q2d(m->min_luminance)) ||
        av_q2d(m->max_luminance) > 10000 || !c->MaxFALL ||
        c->MaxFALL > c->MaxCLL || c->MaxCLL > 10000)
        return 0;
    s->peak = lrint(av_q2d(m->max_luminance));
    s->black = lrint(av_q2d(m->min_luminance) * 10000);
    s->max_cll = c->MaxCLL;
    s->max_fall = c->MaxFALL;
    return 1;
}

struct engine {
    AVCodecContext *context;
    AVPacket *packet;
    AVFrame *picture;
    uint32_t next;
};

static int start(struct engine *e)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    if (!codec)
        return 0;
    e->packet = av_packet_alloc();
    e->picture = av_frame_alloc();
    e->context = avcodec_alloc_context3(codec);
    if (!e->packet || !e->picture || !e->context)
        return 0;
    e->context->thread_count = 6;
    e->context->thread_type = FF_THREAD_SLICE;
    e->context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    e->context->max_pixels = WIDTH * (HEIGHT + 16);
    e->context->err_recognition = AV_EF_EXPLODE;
    e->next = UINT32_MAX;
    return avcodec_open2(e->context, codec, NULL) >= 0;
}

static int decode(struct engine *e, struct request req, const uint8_t *data, struct surface *dest)
{
    if (!req.bytes || req.bytes > INPUT || req.frame >= 3 * 3600 * FPS ||
        req.reserved || req.reset > 1)
        return 0;
    if (req.reset) {
        if (req.frame % FPS)
            return 0;
        avcodec_flush_buffers(e->context);
        e->next = req.frame;
    }
    if (req.frame != e->next || av_new_packet(e->packet, req.bytes) < 0)
        return 0;
    memcpy(e->packet->data, data, req.bytes);
    e->packet->pts = e->packet->dts = req.frame;
    int result = avcodec_send_packet(e->context, e->packet);
    av_packet_unref(e->packet);
    if (result < 0 || avcodec_receive_frame(e->context, e->picture) < 0)
        return 0;
    AVFrame *f = e->picture;
    int ok = e->context->profile == AV_PROFILE_HEVC_MAIN_10 && f->pts == req.frame &&
             (!req.reset || (f->flags & AV_FRAME_FLAG_KEY)) && valid_hdr(f, dest) &&
             av_image_copy_to_buffer(dest->pixels, PLANAR, (const uint8_t *const *)f->data,
                                     f->linesize, f->format, f->width, f->height, 1) == PLANAR;
    av_frame_unref(f);
    if (!ok)
        return 0;
    dest->frame = req.frame;
    preview(dest);
    ++e->next;
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 4)
        return 2;
    int input_fd = atoi(argv[1]), display_fd = atoi(argv[2]), cap = atoi(argv[3]);
    if (input_fd < 3 || display_fd < 3 || (cap != 40 && cap != 100))
        return 2;
    struct rlimit limit = {1536u << 20, 1536u << 20};
    if (setrlimit(RLIMIT_AS, &limit))
        return 2;
    uint8_t *input = mmap(NULL, HEADER + SLOTS * INPUT, PROT_READ | PROT_WRITE, MAP_SHARED, input_fd, BASE);
    struct surface *output = mmap(NULL, SLOTS * sizeof(*output), PROT_READ | PROT_WRITE,
                                  MAP_SHARED, display_fd, 0);
    if (input == MAP_FAILED || output == MAP_FAILED)
        return 2;
    close(input_fd);
    close(display_fd);
    struct control *c = (struct control *)input;
    struct engine engine = {0};
    av_log_set_level(AV_LOG_QUIET);
    build_table();
    if (!start(&engine))
        return 1;
    c->limit = cap;
    atomic_store(&c->magic, MAGIC);
    uint32_t done = 0;
    for (;;) {
        uint32_t target = atomic_load(&c->submitted);
        if (done == target) {
            usleep(500);
            continue;
        }
        if (target - done > SLOTS || done == UINT32_MAX)
            return 1;
        unsigned slot = done % SLOTS;
        struct surface *s = &output[slot];
        atomic_store(&s->serial, 0);
        struct request req = c->packet[slot];
        if (decode(&engine, req, input + HEADER + slot * INPUT, s)) {
            atomic_store(&s->serial, done + 1);
        } else {
            engine.next = UINT32_MAX;
            atomic_store(&c->failed, done + 1);
        }
        atomic_store(&c->completed, ++done);
    }
}
