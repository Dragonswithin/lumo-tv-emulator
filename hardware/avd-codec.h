/* SPDX-License-Identifier: GPL-2.0-or-later */
/* libavcodec behind the video decoder models of the decoder process: the
 * stream decoder (hardware/avd-engine.c), the HEVC decoder
 * (hardware/avd-vdsp.h) and the VP9 decoder (hardware/avd-g2.h).
 *
 * Input is the elementary stream in arbitrary pieces, without PES headers.
 * The parser cuts it into access units, which are decoded at once. A VP9
 * stream has nothing to cut at, so there every piece is one whole frame.
 * VP8 has heads in front of its pictures instead (hardware/avd-vp8.h).
 * codec_feed() reports each coded picture with its exact byte length so
 * the caller can follow the stream position. Two field access units count
 * as one picture, except in HEVC, where every field is a picture. Decoded
 * frames wait in display order for codec_output(), which names the coded
 * picture by number. Before the first picture of a new size, all frames of
 * the old one come out. codec_store() writes a frame into guest memory. The
 * decoder keeps its own reference frames, so a guest frame store is only
 * ever written, never read back.
 *
 * codec_light() gives what an HDR10 stream says about its brightness.
 *
 * codec_open() starts a stream and codec_reset() moves to another place in
 * it, where the parameter sets seen so far still count.
 *
 * All calls come from the engine's single thread. A damaged access unit
 * still produces a picture report. Its frame may never come out. */
#ifndef AVD_CODEC_H
#define AVD_CODEC_H

#include "avd-frames.h"
#include "avd-vp8.h"
#include <libavcodec/avcodec.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/log.h>
#include <libavutil/mastering_display_metadata.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The engine looks at most one picture ahead. The end of a stream adds
 * the sixteen frames a decoder may still hold. */
#define AVD_WAITING 32

/* Low byte of the stream decoder's configuration word. HEVC and VP9 have
 * decoders of their own and numbers that no such byte can reach. */
enum { AVD_AVC = 1, AVD_MPEG2 = 2, AVD_ASP = 5, AVD_VP8 = 10, AVD_MVC = 11, AVD_HEVC = 256, AVD_VP9 };

/* Picture types in the order used by the Linux Amphion driver. */
enum { AVD_B, AVD_P, AVD_I, AVD_IDR };

struct coded_picture {
    uint64_t number, bytes; /* length since the previous picture ended */
    unsigned type;
    bool sequence;          /* carries a sequence header */
    bool entry;             /* decoding can start here */
    bool lost;              /* the decoder refused it, so no frame comes out */
    bool hidden;            /* VP8: only there for later ones, so no frame comes out */
    bool interlaced, bottom_first, repeat;
};

struct sequence {
    unsigned references, buffers, width, height, coded_width, coded_height;
    unsigned rate_x100, sar_width, sar_height, profile, level;
    bool progressive;
};

struct codec {
    int format;
    bool drained;              /* the last access unit was announced */
    const AVCodec *decoder;
    AVCodecContext *scan, *context;
    AVCodecParserContext *parser;
    AVPacket *packet;
    AVFrame *frames[AVD_WAITING]; /* ring, allocated on first use */
    unsigned first, waiting;
    uint64_t count, bytes;
    struct coded_picture half; /* first field waiting for its pair */
    enum AVPictureStructure parity;
    struct vp8_input vp8;
    unsigned told_width, told_height; /* VP8: the last size that a picture has announced */
    bool renewed;              /* VP8: another stream has begun. The caller clears it. */
};

static void codec_close(struct codec *c)
{
    av_parser_close(c->parser);
    avcodec_free_context(&c->scan);
    avcodec_free_context(&c->context);
    av_packet_free(&c->packet);
    vp8_free(&c->vp8);
    for (unsigned i = 0; i < AVD_WAITING; i++) {
        av_frame_free(&c->frames[i]);
    }
    *c = (struct codec){0};
}

static bool codec_open(struct codec *c, int format)
{
    enum AVCodecID id = format == AVD_AVC || format == AVD_MVC ? AV_CODEC_ID_H264 :
                        format == AVD_MPEG2 ? AV_CODEC_ID_MPEG2VIDEO :
                        format == AVD_ASP ? AV_CODEC_ID_MPEG4 :
                        format == AVD_VP8 ? AV_CODEC_ID_VP8 :
                        format == AVD_HEVC ? AV_CODEC_ID_HEVC :
                        format == AVD_VP9 ? AV_CODEC_ID_VP9 : AV_CODEC_ID_NONE;
    codec_close(c);
    c->decoder = avcodec_find_decoder(id);
    if (!c->decoder) {
        return false;
    }
    c->format = format;
    c->parser = av_parser_init(id);
    c->scan = avcodec_alloc_context3(c->decoder);
    c->context = avcodec_alloc_context3(c->decoder);
    c->packet = av_packet_alloc();
    if (!c->parser || !c->scan || !c->context || !c->packet) {
        codec_close(c);
        return false;
    }
    c->context->thread_count = 4;
    c->context->thread_type = FF_THREAD_SLICE;
    c->context->max_pixels = 4096 * 2304;
    /* Every coded picture owns a frame store until it is shown. */
    c->context->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT;
    c->context->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;
    if (avcodec_open2(c->context, c->decoder, NULL) < 0) {
        codec_close(c);
        return false;
    }
    return true;
}

static bool codec_has_sequence(int format, const uint8_t *data, int size)
{
    for (int i = 0; i + 3 < size; i++) {
        if (data[i] || data[i + 1] || data[i + 2] != 1) {
            continue;
        }
        unsigned code = data[i + 3];
        if (format == AVD_MPEG2 ? code == 0xb3 :
            format == AVD_ASP ? code >= 0x20 && code <= 0x2f :
            format == AVD_HEVC ? (code >> 1 & 63) == 33 : (code & 31) == 7) {
            return true;
        }
    }
    return false;
}

static unsigned codec_type(const AVCodecParserContext *p, int format)
{
    switch (p->pict_type) {
    case AV_PICTURE_TYPE_I:
    case AV_PICTURE_TYPE_SI:
        return p->key_frame == 1 && format != AVD_MPEG2 ? AVD_IDR : AVD_I;
    case AV_PICTURE_TYPE_B:
        return AVD_B;
    default:
        return AVD_P;
    }
}

/* Empty the decoder. It refuses a new packet while a frame is waiting. */
static void codec_collect(struct codec *c)
{
    while (c->waiting < AVD_WAITING) {
        AVFrame **slot = &c->frames[(c->first + c->waiting) % AVD_WAITING];
        if ((!*slot && !(*slot = av_frame_alloc())) ||
            avcodec_receive_frame(c->context, *slot) < 0) {
            return;
        }
        c->waiting++;
    }
}

/* The next frame in display order, or NULL. Its pts is the number of the
 * coded picture. codec_release() drops it. */
static const AVFrame *codec_output(const struct codec *c)
{
    return c->waiting ? c->frames[c->first] : NULL;
}

static void codec_release(struct codec *c)
{
    av_frame_unref(c->frames[c->first]);
    c->first = (c->first + 1) % AVD_WAITING;
    c->waiting--;
}

/* No more input. The decoder gives up every frame it still holds. */
static void codec_drain(struct codec *c)
{
    avcodec_send_packet(c->context, NULL);
    codec_collect(c);
    c->drained = true;
}

static void codec_resume(struct codec *c)
{
    avcodec_flush_buffers(c->context);
    c->drained = false;
}

/* Forget the input and the frames of a stream that goes on elsewhere. The
 * parser and the decoder keep their parameter sets, because the new place
 * may have none in front. */
static void codec_reset(struct codec *c)
{
    enum { NOISE = 8 };
    static const uint8_t noise[NOISE + AV_INPUT_BUFFER_PADDING_SIZE] = {255, 255, 255, 255, 255, 255, 255, 255};
    if (!c->format) {
        return;
    }
    vp8_clear(&c->vp8);
    /* Bytes without a zero complete whatever start code or header the parser
     * has begun. It hands over its unit at the end of a stream. Either can
     * take a second call. */
    for (unsigned i = 0; i < 4; i++) {
        uint8_t *unit;
        int length;
        av_parser_parse2(c->parser, c->scan, &unit, &length, noise, i < 2 ? NOISE : 0,
                         AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    }
    while (c->waiting) {
        codec_release(c);
    }
    c->half.bytes = 0;
    codec_resume(c);
}

/* Whether the unit that the parser has just returned starts another picture
 * size than the decoder's. A parser that knows no size reports zero. */
static bool codec_resized(const struct codec *c)
{
    const AVCodecParserContext *p = c->parser;
    const AVCodecContext *a = c->context;
    return p->coded_width > 0 && a->coded_width > 0 &&
           ((p->coded_width + 15) / 16 != (a->coded_width + 15) / 16 ||
            (p->coded_height + 15) / 16 != (a->coded_height + 15) / 16);
}

/* The same as codec_feed() for VP8. The end of the input means nothing. The
 * begin of another stream gives all reference frames back. */
static int codec_feed_vp8(struct codec *c, const uint8_t *data, int size, struct coded_picture *out, bool *ready)
{
    enum vp8_kind kind;
    int used = vp8_feed(&c->vp8, data, size, AV_INPUT_BUFFER_PADDING_SIZE, &kind);
    *ready = false;
    if (used < 0) {
        return -1;
    }
    c->half.bytes += used; /* since the last picture ended */
    if (kind == VP8_BEGIN) {
        codec_resume(c);
        c->renewed = true;
    } else if (kind == VP8_PICTURE) {
        struct vp8_picture p = vp8_picture(&c->vp8);
        *out = (struct coded_picture){
            .number = c->count++, .bytes = c->half.bytes, .type = p.key ? AVD_I : AVD_P,
            .sequence = c->told_width != c->vp8.width || c->told_height != c->vp8.height,
            .entry = p.key, .hidden = p.hidden,
        };
        c->half.bytes = 0;
        c->told_width = c->vp8.width;
        c->told_height = c->vp8.height;
        if (av_new_packet(c->packet, p.bytes) < 0) {
            return -1;
        }
        memcpy(c->packet->data, p.data, p.bytes);
        c->packet->pts = c->packet->dts = out->number;
        out->lost = !p.fits || avcodec_send_packet(c->context, c->packet) < 0;
        av_packet_unref(c->packet);
        codec_collect(c);
        *ready = true;
    }
    return used;
}

/* Returns the number of input bytes taken, or -1 without memory. *ready is
 * set when *out describes a complete picture. size zero ends the stream:
 * call again until *ready stays clear. data needs libavcodec's padding. */
static int codec_feed(struct codec *c, const uint8_t *data, int size,
                      struct coded_picture *out, bool *ready)
{
    if (c->format == AVD_VP8) {
        return codec_feed_vp8(c, data, size, out, ready);
    }
    uint8_t *unit;
    int length;
    /* For AVC the decoder can keep the opening rate through a change of
     * sequence at the same size. The parser reports the current header,
     * but leaves its old value untouched when timing is absent. */
    if (c->format == AVD_AVC || c->format == AVD_MVC) {
        c->scan->framerate = (AVRational){0, 1};
    }
    int used = av_parser_parse2(c->parser, c->scan, &unit, &length, data, size,
                                AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    *ready = false;
    if (used < 0) {
        return -1;
    }
    if (size && c->drained) {
        codec_resume(c); /* the stream goes on after all */
    }
    if (!length) {
        if (!size && c->half.bytes) {
            *out = c->half;
            c->half.bytes = 0;
            *ready = true;
        }
        return used;
    }
    const AVCodecParserContext *p = c->parser;
    bool field = c->format != AVD_MPEG2 && c->format != AVD_HEVC &&
                 (p->picture_structure == AV_PICTURE_STRUCTURE_TOP_FIELD ||
                  p->picture_structure == AV_PICTURE_STRUCTURE_BOTTOM_FIELD);
    bool second = field && c->half.bytes && p->picture_structure != c->parity;
    struct coded_picture picture = {
        .number = second ? c->half.number : c->count++,
        .bytes = length,
        .type = codec_type(p, c->format),
        .sequence = codec_has_sequence(c->format, unit, length),
        .interlaced = p->field_order > AV_FIELD_PROGRESSIVE,
        .bottom_first = p->field_order == AV_FIELD_BB || p->field_order == AV_FIELD_BT,
        .repeat = p->repeat_pict > 1,
    };
    /* A stream with gradual refresh has recovery points in place of I pictures. */
    picture.entry = picture.type >= AVD_I || picture.sequence || p->key_frame == 1;
    if (picture.sequence && codec_resized(c)) {
        codec_drain(c);
        codec_resume(c);
    }
    if (av_new_packet(c->packet, length) < 0) {
        return -1;
    }
    memcpy(c->packet->data, unit, length);
    c->packet->pts = c->packet->dts = picture.number;
    picture.lost = avcodec_send_packet(c->context, c->packet) < 0;
    av_packet_unref(c->packet);
    codec_collect(c);

    if (second) {
        c->half.bytes += picture.bytes;
        c->half.lost &= picture.lost;
        *out = c->half;
        c->half.bytes = 0;
        *ready = true;
    } else if (field) {
        /* An unpaired field stays in the stream position of the next. */
        picture.bytes += c->half.bytes;
        c->half = picture;
        c->parity = p->picture_structure;
    } else {
        picture.bytes += c->half.bytes;
        c->half.bytes = 0;
        *out = picture;
        *ready = true;
    }
    return used;
}

/* Write a frame into guest luma and CbCr planes of one pitch, with room
 * for the given even number of luma rows. A larger frame is cut. Eight-bit
 * planes take only eight-bit frames and packed planes only ten-bit ones, as
 * in the TV. Any other pixel format leaves the planes alone. */
static void codec_store(const AVFrame *f, uint8_t *luma, uint8_t *chroma, enum avd_samples form,
                        uint32_t pitch, uint32_t rows)
{
    bool packed = form == AVD_PACKED;
    if (packed ? f->format != AV_PIX_FMT_YUV420P10LE :
                 f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) {
        return;
    }
    unsigned width = f->width, height = f->height, most = packed ? pitch / 5 * 4 : pitch;
    width = width < most ? width : most;
    height = height < rows ? height : rows;
    union { uint8_t bytes[AVD_PITCH + 8]; uint16_t words[AVD_PITCH + 8]; } line = {0};
    for (unsigned y = 0; y < height; y++) {
        const uint8_t *in = f->data[0] + (ptrdiff_t)y * f->linesize[0];
        memcpy(&line, in, packed ? 2 * width : width);
        packed ? avd_pack_row(luma, pitch, y, line.words, width) :
                 avd_put_row(luma, form, pitch, y, line.bytes, width);
    }
    for (unsigned y = 0; y < (height + 1) / 2; y++) {
        const uint8_t *cb = f->data[1] + (ptrdiff_t)y * f->linesize[1];
        const uint8_t *cr = f->data[2] + (ptrdiff_t)y * f->linesize[2];
        if (packed) {
            for (unsigned x = 0; x < (width + 1) / 2; x++) {
                line.words[2 * x] = AV_RL16(cb + 2 * x);
                line.words[2 * x + 1] = AV_RL16(cr + 2 * x);
            }
            avd_pack_row(chroma, pitch, y, line.words, width);
        } else {
            for (unsigned x = 0; x < (width + 1) / 2; x++) {
                line.bytes[2 * x] = cb[x];
                line.bytes[2 * x + 1] = cr[x];
            }
            avd_put_row(chroma, form, pitch, y, line.bytes, (width + 1) & ~1u);
        }
    }
}

static bool codec_sequence(const struct codec *c, struct sequence *s)
{
    const AVCodecContext *a = c->context;
    if (c->format == AVD_VP8) {
        /* The size of the last begin. All the rest is the same for every stream. */
        const struct vp8_input *v = &c->vp8;
        *s = (struct sequence){
            .references = 3, .width = v->width, .height = v->height,
            .coded_width = (v->width + 15) & ~15, .coded_height = (v->height + 15) & ~15,
            .rate_x100 = 3000, .progressive = true,
        };
        return true;
    }
    if (a->width <= 0 || a->height <= 0) {
        return false;
    }
    /* H.264 table A-1 in macroblocks, limited to sixteen frames. */
    static const struct { int level, blocks; } dpb[] = {
        {10, 396}, {11, 900}, {13, 2376}, {21, 4752}, {30, 8100}, {31, 18000},
        {32, 20480}, {41, 32768}, {42, 34816}, {50, 110400}, {62, 184320},
    };
    AVRational rate = (c->format == AVD_AVC || c->format == AVD_MVC) ? c->scan->framerate : a->framerate;
    *s = (struct sequence){
        .references = a->refs > 0 ? a->refs : 1,
        .width = a->width, .height = a->height,
        .coded_width = (a->coded_width + 15) & ~15, .coded_height = (a->coded_height + 15) & ~15,
        .rate_x100 = rate.den > 0 && rate.num > 0 ? av_rescale(rate.num, 100, rate.den) : 0,
        .sar_width = a->sample_aspect_ratio.num, .sar_height = a->sample_aspect_ratio.den,
        .profile = a->profile > 0 ? a->profile & 255 : 0, .level = a->level > 0 ? a->level & 255 : 0,
        .progressive = c->parser->field_order <= AV_FIELD_PROGRESSIVE,
    };
    s->buffers = 16;
    if (c->format == AVD_MPEG2 || c->format == AVD_ASP) {
        s->references = 2;
        s->buffers = 3;
    } else {
        int size = (s->coded_width / 16) * (s->coded_height / 16);
        for (unsigned i = 0; i < sizeof(dpb) / sizeof(*dpb); i++) {
            if (a->level <= dpb[i].level) {
                s->buffers = size ? dpb[i].blocks / size : 16;
                break;
            }
        }
        s->buffers = s->buffers > 16 ? 16 : s->buffers;
        s->buffers = s->buffers < s->references ? s->references : s->buffers;
    }
    return true;
}

/* The light of an HDR10 frame in seven words: green, blue, red and white as
 * x in the low half and y in the high one, the mastering display's most and
 * least light, then the content's greatest light, and its greatest mean in
 * the high half. Units are those of the stream: 0.00002, 0.0001 and 1 cd/m2.
 * Returns false when the stream describes no mastering display. */
static inline bool codec_light(const AVFrame *f, uint32_t words[7])
{
    static const unsigned order[] = {1, 2, 0}; /* libavcodec has red first */
    const AVFrameSideData *display = av_frame_get_side_data(f, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
    const AVFrameSideData *content = av_frame_get_side_data(f, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
    const AVMasteringDisplayMetadata *m = display ? (const void *)display->data : NULL;
    if (!m || !m->has_primaries || !m->has_luminance) {
        return false;
    }
    for (unsigned i = 0; i < 4; i++) {
        const AVRational *point = i < 3 ? m->display_primaries[order[i]] : m->white_point;
        words[i] = (av_rescale(point[0].num, 50000, point[0].den) & 0xffff) |
                   (uint32_t)av_rescale(point[1].num, 50000, point[1].den) << 16;
    }
    words[4] = av_rescale(m->max_luminance.num, 10000, m->max_luminance.den);
    words[5] = av_rescale(m->min_luminance.num, 10000, m->min_luminance.den);
    words[6] = 0;
    if (content) {
        const AVContentLightMetadata *light = (const void *)content->data;
        words[6] = (light->MaxCLL & 0xffff) | light->MaxFALL << 16;
    }
    return true;
}

#endif
