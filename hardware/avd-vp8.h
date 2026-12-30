/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VP8 in the input of the stream decoder model (hardware/avd-engine.c).
 *
 * The stream decoder finds everything by start codes, and VP8 has none. So
 * whoever fills the input puts sixteen bytes in front of every picture: a
 * start code with a kind, the length of everything behind the kind, and the
 * size of the picture. The Linux driver for the same block ("amphion",
 * vpu_malone.c) documents them. VP8_BEGIN carries the head of an IVF file
 * and starts a stream. VP8_PICTURE carries eight bytes that nobody reads,
 * then one picture (RFC 6386).
 *
 * vp8_feed() takes the input in arbitrary pieces and stops behind each
 * whole begin or picture. It looks for the next start code only there, so
 * the same bytes inside a picture, and zeros between two of them, do no
 * harm. The decoder's own program was read for what it passes over: heads
 * and begins with a side of zero or more than 2048, everything before the
 * first begin, and up to the first key picture after a begin or a flush.
 * It takes the size from the begin and not from the key picture, so the
 * two have to agree.
 *
 * vp8_clear() forgets the input at a flush, after which the last begin
 * still counts. vp8_free() ends a stream. */
#ifndef AVD_VP8_H
#define AVD_VP8_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define VP8_MOST 2048u
enum { VP8_HEAD = 16, VP8_FILE = 32, VP8_UNREAD = 8, VP8_KEY = 10 };
enum vp8_kind { VP8_NOTHING, VP8_BEGIN = 0x31, VP8_PICTURE };

struct vp8_input {
    uint8_t head[VP8_HEAD];
    unsigned have;           /* bytes of the head */
    uint8_t *content;        /* of the present head, with the padding behind it */
    uint32_t length, left;   /* all of it, and what has not come yet */
    bool whole;              /* the head has come */
    unsigned width, height;  /* what the last begin says, or zero */
    bool fresh;              /* the next picture has to stand for itself */
};

struct vp8_picture { const uint8_t *data; uint32_t bytes; bool key, hidden, fits; };

static inline void vp8_clear(struct vp8_input *v)
{
    v->have = v->left = 0;
    v->whole = false;
    v->fresh = true;
}

static inline void vp8_free(struct vp8_input *v)
{
    free(v->content);
    *v = (struct vp8_input){.fresh = true};
}

static inline bool vp8_size(unsigned width, unsigned height)
{
    return width && height && width <= VP8_MOST && height <= VP8_MOST;
}

/* One byte of a head. A start code has at least two zeros. */
static inline void vp8_byte(struct vp8_input *v, uint8_t byte)
{
    v->head[v->have++] = byte;
    if (v->have <= 3 && byte != (v->have == 3)) {
        v->have = byte ? 0 : 2;
    } else if (v->have == 4 && byte != VP8_BEGIN && byte != VP8_PICTURE) {
        v->have = !byte; /* the first zero of the next one */
    }
}

/* What the content is worth. */
static inline enum vp8_kind vp8_judge(struct vp8_input *v)
{
    const uint8_t *h = v->head, *c = v->content;
    if (!vp8_size(h[10] << 8 | h[11], h[13] << 8 | h[14])) {
        return VP8_NOTHING;
    }
    if (h[3] == VP8_BEGIN) {
        unsigned width = v->length < VP8_FILE ? 0 : c[12] | c[13] << 8, height = v->length < VP8_FILE ? 0 : c[14] | c[15] << 8;
        if (!vp8_size(width, height)) {
            return VP8_NOTHING;
        }
        v->width = width;
        v->height = height;
        v->fresh = true;
        return VP8_BEGIN;
    }
    if (!v->width || v->length < VP8_UNREAD + 3 ||
        (v->fresh && (c[VP8_UNREAD] & 1 || v->length < VP8_UNREAD + VP8_KEY))) {
        return VP8_NOTHING;
    }
    v->fresh = false;
    return VP8_PICTURE;
}

/* Returns how many bytes were taken, or -1 without memory. *kind says what
 * has just ended with them. padding is what the reader of a picture needs
 * behind its last byte. */
static inline int vp8_feed(struct vp8_input *v, const uint8_t *data, int size, unsigned padding, enum vp8_kind *kind)
{
    int used = 0;
    *kind = VP8_NOTHING;
    while (used < size) {
        if (!v->whole) {
            vp8_byte(v, data[used++]);
            if (v->have < VP8_HEAD) {
                continue;
            }
            uint32_t length = v->head[4] << 16 | v->head[5] << 8 | v->head[7];
            v->length = v->left = length > VP8_HEAD - 4 ? length - (VP8_HEAD - 4) : 0;
            uint8_t *content = realloc(v->content, v->length + padding);
            if (!content) {
                return -1;
            }
            memset(content + v->length, 0, padding);
            v->content = content;
            v->whole = true;
        }
        uint32_t part = (uint32_t)(size - used) < v->left ? (uint32_t)(size - used) : v->left;
        memcpy(v->content + v->length - v->left, data + used, part);
        v->left -= part;
        used += part;
        if (!v->left) {
            v->whole = false;
            v->have = 0;
            if ((*kind = vp8_judge(v))) {
                break;
            }
        }
    }
    return used;
}

/* The picture that has just ended. */
static inline struct vp8_picture vp8_picture(const struct vp8_input *v)
{
    const uint8_t *data = v->content + VP8_UNREAD;
    uint32_t bytes = v->length - VP8_UNREAD;
    bool key = !(data[0] & 1);
    return (struct vp8_picture){
        .data = data, .bytes = bytes, .key = key, .hidden = !(data[0] & 16),
        .fits = !key || (bytes >= VP8_KEY && ((data[6] | data[7] << 8) & 0x3fff) == v->width &&
                         ((data[8] | data[9] << 8) & 0x3fff) == v->height),
    };
}

#endif
