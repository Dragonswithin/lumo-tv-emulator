/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Find the headers of a VP9 frame from behind (hardware/avd-vp9.h). The
 * headers are written here bit by bit, with every optional part of the
 * syntax, because encoders use only a few of them. tests/test_vp9.py plays
 * whole streams. */
#include "../hardware/avd-vp9.h"
#include <assert.h>
#include <string.h>

static uint8_t memory[200000];
static unsigned at; /* in bits */

static void put(unsigned count, unsigned value)
{
    while (count--) {
        memory[at / 8] = (memory[at / 8] & ~(0x80 >> at % 8)) | (value >> count & 1) << (7 - at % 8);
        at++;
    }
}

struct frame {
    bool inter, shown, resilient, intra, display, filter, deltas, quantizers, map, times, data;
    unsigned reference; /* the one with the size, or 0 */
    unsigned refresh, width, height, level, sharpness, quantizer, columns_log2, rows_log2, compressed;
};

/* Write both headers so that the tiles start at this byte. */
static unsigned headers(const struct frame *f, unsigned tiles)
{
    /* The length is only known afterwards, so write twice. */
    unsigned bytes = 0;
    for (unsigned pass = 0; pass < 2; pass++) {
        at = 8 * (tiles - f->compressed - (pass ? bytes : 128));
        unsigned from = at, blocks = (f->width + 63) / 64, most = 0;
        put(5, 0x10);
        put(1, f->inter);
        put(1, f->shown);
        put(1, f->resilient);
        if (!f->inter) {
            put(24, VP9_SYNC);
            put(4, 5);
        } else {
            if (!f->shown) {
                put(1, f->intra);
            }
            put(f->resilient ? 0 : 2, 3);
            if (f->intra) {
                put(24, VP9_SYNC);
            }
            put(8, f->refresh);
            if (!f->intra) {
                put(12, 0xabc);
                put(f->reference ? f->reference - 1 : 3, 0);
                put(f->reference ? 1 : 0, 1);
            }
        }
        if (!f->inter || f->intra || !f->reference) {
            put(16, f->width - 1);
            put(16, f->height - 1);
        }
        put(1, f->display);
        put(f->display ? 32 : 0, 0xffffffff);
        if (f->inter && !f->intra) {
            put(1, 1);
            put(f->filter ? 1 : 3, f->filter ? 1 : 3);
        }
        put(f->resilient ? 2 : 4, 15);
        put(6, f->level);
        put(3, f->sharpness);
        put(1, f->deltas);
        put(f->deltas ? 1 : 0, 1);
        for (unsigned i = 0; f->deltas && i < 6; i++) {
            put(i % 2 ? 8 : 1, i % 2 ? 255 : 0);
        }
        put(8, f->quantizer);
        for (unsigned i = 0; i < 3; i++) {
            put(f->quantizers ? 6 : 1, f->quantizers ? 63 : 0);
        }
        put(1, f->map || f->data);
        if (f->map || f->data) {
            put(1, f->map);
            for (unsigned i = 0; f->map && i < 7; i++) {
                put(i % 3 ? 9 : 1, i % 3 ? 511 : 0);
            }
            if (f->map) {
                put(1, f->times);
            }
            for (unsigned i = 0; f->times && i < 3; i++) {
                put(9, 511);
            }
            put(1, f->data);
            put(f->data ? 1 : 0, 1);
            for (unsigned i = 0; f->data && i < 8; i++) {
                put(10, 1023);
                put(i % 2 ? 8 : 1, i % 2 ? 255 : 0);
                put(3, 7);
                put(1, 1);
            }
        }
        while (blocks >> (most + 1) >= 4) {
            most++;
        }
        unsigned split = blocks > 64;
        assert(f->columns_log2 >= split && f->columns_log2 <= most);
        for (; split < f->columns_log2; split++) {
            put(1, 1);
        }
        put(split < most ? 1 : 0, 0);
        put(f->rows_log2 ? 2 : 1, f->rows_log2 ? f->rows_log2 | 2 : 0);
        put(16, f->compressed);
        put(-at & 7, 0);
        bytes = (at - from) / 8;
    }
    return bytes;
}

static struct vp9_expected expected(const struct frame *f)
{
    return (struct vp9_expected){(f->width + 7) / 8, (f->height + 7) / 8, f->level, f->sharpness, f->quantizer};
}

/* Every part on its own and all together, for each kind of frame. */
static void check_syntax(void)
{
    static const struct { uint16_t width, columns_log2; } sizes[] = {{255, 0}, {512, 1}, {1920, 2}, {3840, 0}, {4160, 1}, {8192, 5}};
    for (unsigned kind = 0; kind < 5; kind++) {
        for (unsigned part = 0; part < 64; part++) {
            struct frame f = {
                .inter = kind, .shown = kind == 1 || (!kind && part & 1), .intra = kind == 2,
                .reference = kind == 4 ? 1 + part % 3 : 0, .refresh = 0x5a, .resilient = part & 2,
                .display = part & 4, .filter = part & 8, .deltas = part & 16, .quantizers = part & 32,
                .map = part % 5 == 1 || part % 5 == 4, .times = part % 5 == 4, .data = part % 5 == 2 || part % 5 == 4,
                .width = sizes[part % 6].width, .height = 1 + 37 * part, .level = part, .sharpness = part % 8,
                .quantizer = 4 * part + 3, .columns_log2 = sizes[part % 6].columns_log2, .rows_log2 = part % 3,
                .compressed = 1 + 9 * part,
            };
            struct vp9_expected e = expected(&f);
            struct vp9_header h;
            memset(memory, 0, sizeof(memory));
            unsigned bytes = headers(&f, 4096), n = bytes + f.compressed;
            assert(vp9_find(memory + 4096, 4096, &e, &h) == n && vp9_find(memory + 4096, n, &e, &h) == n);
            assert(h.bytes == bytes && h.compressed == f.compressed && h.fits && h.hidden == !f.shown);
            assert(h.refresh == (kind ? 0x5a : 0xff) && h.key == !kind);
            /* The references in 0xabc are 5, 5 and 6. */
            assert(h.references == (kind && kind != 2 ? 0x60 : 0));
            assert(h.context == (kind && kind != 2 && !f.resilient ? 3 : 0));
            assert(!vp9_find(memory + 4096, n - 1, &e, &h) && !vp9_find(memory + 4095, 4095, &e, &h));
            /* The registers' size has to agree if the header has one. */
            struct vp9_expected other = e;
            other.rows++;
            assert(vp9_find(memory + 4096, 4096, &other, &h) == (kind == 4 ? n : 0));
            other = e;
            other.columns++;
            assert(kind == 4 || !vp9_find(memory + 4096, 4096, &other, &h));
            /* Other settings make a poor match, but still one. */
            other = e;
            other.level ^= 1;
            assert(vp9_find(memory + 4096, 4096, &other, &h) == n && !h.fits);
            other = e;
            other.sharpness ^= 1;
            assert(vp9_find(memory + 4096, 4096, &other, &h) == n && !h.fits);
            other = e;
            other.quantizer ^= 1;
            assert(vp9_find(memory + 4096, 4096, &other, &h) == n && h.fits == (f.map || f.data));
            /* The third byte belongs to a sync code or to references. */
            memory[4096 - n + 2] ^= 0x10;
            assert(vp9_find(memory + 4096, 4096, &e, &h) == (kind == 0 || kind == 2 ? 0 : n));
        }
    }
}

static void check_damage(void)
{
    const struct frame key = {.shown = true, .width = 640, .height = 360, .level = 9, .quantizer = 60, .compressed = 200};
    struct vp9_expected e = expected(&key);
    struct vp9_header h;
    memset(memory, 0, sizeof(memory));
    unsigned bytes = headers(&key, 4096);
    uint8_t *start = memory + 4096 - 200 - bytes, saved[64];
    memcpy(saved, start, sizeof(saved));
    /* Marker, profile, repeated frame, sync code, and the padding bits. */
    static const struct { uint8_t byte, bit; } flips[] = {{0, 0x80}, {0, 0x20}, {0, 0x10}, {0, 0x08}, {1, 0x01}, {3, 0x40}};
    for (unsigned i = 0; i < sizeof(flips) / sizeof(*flips); i++) {
        start[flips[i].byte] ^= flips[i].bit;
        assert(!vp9_find(memory + 4096, 4096, &e, &h));
        memcpy(start, saved, sizeof(saved));
    }
    assert(vp9_find(memory + 4096, 4096, &e, &h) == 200 + bytes);
    start[bytes - 1] ^= 1;
    assert(!vp9_find(memory + 4096, 4096, &e, &h));
    /* A compressed header has at least one byte, and at most 65535. */
    memset(memory, 0, sizeof(memory));
    struct frame f = key;
    f.compressed = 0;
    headers(&f, 4096);
    assert(!vp9_find(memory + 4096, 4096, &e, &h));
    f.compressed = 65535;
    bytes = headers(&f, 100000);
    assert(vp9_find(memory + 100000, 100000, &e, &h) == 65535 + bytes);
}

/* Data that looks like headers, on either side of the real ones. */
static void check_choice(void)
{
    const struct frame real = {.inter = true, .shown = true, .reference = 1, .width = 640, .height = 360, .level = 9,
                               .sharpness = 2, .quantizer = 60, .compressed = 900};
    struct frame near = real, far = real;
    struct vp9_expected e = expected(&real);
    struct vp9_header h;
    near.compressed = 300;
    near.quantizer = 61;
    far.compressed = 2000;
    far.level = 10;
    memset(memory, 0, sizeof(memory));
    unsigned far_bytes = headers(&far, 4096);
    assert(vp9_find(memory + 4096, 4096, &e, &h) == 2000 + far_bytes && !h.fits);
    unsigned near_bytes = headers(&near, 4096);
    assert(vp9_find(memory + 4096, 4096, &e, &h) == 300 + near_bytes && !h.fits && h.compressed == 300);
    unsigned bytes = headers(&real, 4096);
    assert(vp9_find(memory + 4096, 4096, &e, &h) == 900 + bytes && h.fits && h.compressed == 900);
    near.quantizer = real.quantizer;
    headers(&near, 4096);
    assert(vp9_find(memory + 4096, 4096, &e, &h) == 300 + near_bytes && h.fits);
}

/* What the TV's driver would get wrong, one frame after the other. */
static void check_stock_faults(void)
{
    static const struct { uint8_t key, references, refresh, context, fault; } frames[] = {
        {0, 0x01, 0x01, 0, VP9_WRONG_REFERENCE},                      /* no key frame yet */
        {1, 0, 0xff, 0, VP9_FINE}, {0, 0x07, 0x01, 0, VP9_FINE}, {0, 0x07, 0x00, 1, VP9_FINE},
        {0, 0x07, 0x01, 3, VP9_FINE}, {0, 0x07, 0x01, 3, VP9_FINE}, {0, 0x07, 0x01, 0, VP9_WRONG_CONTEXT},
        {0, 0x07, 0x01, 0, VP9_FINE}, {0, 0x07, 0x01, 3, VP9_FINE}, {0, 0x07, 0x01, 2, VP9_WRONG_CONTEXT},
        {0, 0x0b, 0x01, 0, VP9_WRONG_REFERENCE}, {0, 0x03, 0x88, 0, VP9_FINE}, {0, 0x8b, 0x01, 0, VP9_FINE},
        {0, 0x03, 0x01, 3, VP9_FINE}, {1, 0, 0xff, 0, VP9_FINE}, {0, 0x01, 0x01, 0, VP9_FINE},
        {0, 0x09, 0x01, 0, VP9_WRONG_REFERENCE},
    };
    struct vp9_history past = {0};
    for (unsigned i = 0; i < sizeof(frames) / sizeof(*frames); i++) {
        struct vp9_header h = {.key = frames[i].key, .references = frames[i].references,
                               .refresh = frames[i].refresh, .context = frames[i].context};
        assert(vp9_stock_fault(&past, &h) == (enum vp9_fault)frames[i].fault);
    }
}

int main(void)
{
    check_syntax();
    check_stock_faults();
    check_damage();
    check_choice();
    return 0;
}
