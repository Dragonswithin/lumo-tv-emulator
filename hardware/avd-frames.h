/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Frame-store geometry and pixel layout for the decoder models of the
 * decoder process (hardware/avd-engine.c, hardware/avd-vdsp.h,
 * hardware/avd-g2.h). Pure memory code with no guest protocol and no
 * libavcodec types.
 *
 * A frame has a luma plane and an interleaved CbCr plane of half its
 * height, both with the pitch that the firmware chose. The stream decoder
 * keeps the two in one store, laid out by avd_layout(). After the chroma
 * rows comes one 2 KiB block that belongs to the firmware, which keeps its
 * own frame record there. The HEVC decoder has a memory region per plane,
 * with the record behind the luma rows. Pixel writes stop before it. The
 * VP9 decoder gets the address of each plane from the firmware.
 *
 * AVD_TILES are 4x4-byte tiles in raster order: byte x of row y sits at
 * (y/4)*pitch*4 + (x/4)*16 + (y%4)*4 + x%4. That order is documented by a
 * stock library that samples VP9 frames. Using it for MPEG-2 and MPEG-4 is
 * an assumption. H.264 and VP9 use AVD_ROWS. HEVC uses AVD_ROWS or
 * AVD_PACKED. The HEVC firmware crops 128 columns by adding 128 bytes to
 * a plane's address, or 160 for ten-bit video, so four ten-bit
 * samples take five bytes. That the first one has the lowest bits is an
 * assumption. */
#ifndef AVD_FRAMES_H
#define AVD_FRAMES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AVD_RECORD 2048u
#define AVD_PITCH  8192u /* the longest row in bytes */

enum avd_samples { AVD_TILES, AVD_ROWS, AVD_PACKED };

/* A decoded frame in guest memory. Its planes have room for pitch * rows
 * bytes of luma and half as many of CbCr. */
struct picture_source {
    const uint8_t *luma, *chroma;
    enum avd_samples form;
    uint32_t pitch, rows;
    unsigned width, height;
};

struct avd_layout {
    uint32_t pitch, rows;   /* bytes, aligned luma rows */
    uint32_t chroma, bytes; /* offset of CbCr, whole store with the record */
};

/* The AVC and MVC sequence setup counts 16 x 16 blocks before cropping.
 * Revision 7 alone accepts 160 columns. The slice reader has a separate
 * limit of 8192 blocks. The M60-D1 showed the ordinary 120-column limit. */
enum avd_limit { AVC_FITS, AVC_TOO_WIDE, AVC_REFUSED };

static inline enum avd_limit avd_avc_size(unsigned width, unsigned height, unsigned version)
{
    unsigned columns = width / 16 + (width % 16 != 0);
    unsigned rows = height / 16 + (height % 16 != 0);
    if (rows > 68) {
        return AVC_REFUSED;
    }
    if (columns > (version == 7 ? 160u : 120u)) {
        return AVC_TOO_WIDE;
    }
    return columns * rows > 8192 ? AVC_REFUSED : AVC_FITS;
}

static inline bool avd_layout(struct avd_layout *l, uint32_t pitch, uint32_t height, unsigned align)
{
    if (!pitch || (pitch & 15) || pitch > AVD_PITCH || !height || height > 4096) {
        return false;
    }
    l->pitch = pitch;
    l->rows = (height + align - 1) & ~(align - 1);
    l->chroma = l->rows * pitch;
    l->bytes = ((l->chroma + l->chroma / 2 + AVD_RECORD - 1) & ~(AVD_RECORD - 1)) + AVD_RECORD;
    return true;
}

static inline size_t avd_tile(uint32_t pitch, unsigned x, unsigned y)
{
    return (size_t)(y / 4) * pitch * 4 + (x / 4) * 16 + (y % 4) * 4 + x % 4;
}

/* Copy one row of bytes into a plane of tiles or rows. count is rounded up
 * to a whole tile, so source rows need three readable bytes past an uneven
 * width. */
static inline void avd_put_row(uint8_t *plane, enum avd_samples form, uint32_t pitch, unsigned y,
                               const uint8_t *row, unsigned count)
{
    if (form == AVD_ROWS) {
        memcpy(plane + (size_t)y * pitch, row, count);
        return;
    }
    uint8_t *out = plane + avd_tile(pitch, 0, y);
    for (unsigned x = 0; x < count; x += 4, out += 16) {
        memcpy(out, row + x, 4);
    }
}

/* The same for ten-bit samples, which need up to three more words. */
static inline void avd_pack_row(uint8_t *plane, uint32_t pitch, unsigned y, const uint16_t *row, unsigned count)
{
    uint8_t *out = plane + (size_t)y * pitch;
    for (unsigned x = 0; x < count; x += 4, out += 5) {
        uint64_t four = row[x] | (uint64_t)row[x + 1] << 10 | (uint64_t)row[x + 2] << 20 | (uint64_t)row[x + 3] << 30;
        for (unsigned k = 0; k < 5; k++) {
            out[k] = four >> 8 * k;
        }
    }
}

/* Read a row back as bytes. Ten-bit samples lose their two low bits. */
static inline void avd_get_row(const uint8_t *plane, enum avd_samples form, uint32_t pitch, unsigned y,
                               uint8_t *row, unsigned count)
{
    const uint8_t *in = plane + (form == AVD_TILES ? avd_tile(pitch, 0, y) : (size_t)y * pitch);
    if (form == AVD_ROWS) {
        memcpy(row, in, count);
    } else if (form == AVD_TILES) {
        for (unsigned x = 0; x < count; x += 4, in += 16) {
            memcpy(row + x, in, 4);
        }
    } else {
        for (unsigned x = 0; x < count; x += 4, in += 5) {
            for (unsigned k = 0; k < 4; k++) {
                row[x + k] = (in[k] >> (2 * k + 2) | in[k + 1] << (6 - 2 * k)) & 255;
            }
        }
    }
}

#endif
