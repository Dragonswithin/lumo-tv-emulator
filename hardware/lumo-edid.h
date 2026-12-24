/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Capabilities of the two-block EDIDs used by the M60-D1.
 * Decode the video and audio fields used by the external test generator.
 * Keep product names, serial numbers and raw blocks inside the device. */
#ifndef LUMO_EDID_H
#define LUMO_EDID_H

#include <stdint.h>
#include <string.h>

enum {
    SX7A_EDID_WRITTEN = 1,
    SX7A_EDID_VALID = 2,
    SX7A_EDID_UHD60 = 4,
    SX7A_EDID_UHD60_420 = 8,
    SX7A_EDID_PQ = 16,
    SX7A_EDID_1080_120 = 32,
    SX7A_EDID_Y444 = 64,
    SX7A_EDID_Y422 = 128,
    SX7A_EDID_SCDC = 256,
    SX7A_EDID_HLG = 512,
    SX7A_EDID_BASIC_AUDIO = 1024,
    SX7A_EDID_RGB10 = 2048,
    SX7A_EDID_Y444_10 = 4096,
    SX7A_EDID_Y420_10 = 8192,
    SX7A_EDID_HDR_TYPE1 = 16384,
    /* On rejection, the high half names the first failed check.
     * Do not export bytes from a partial or malformed table. */
    SX7A_EDID_HEADER_ERROR = 1u << 16,
    SX7A_EDID_LAYOUT_ERROR = 2u << 16,
    SX7A_EDID_BASE_CHECKSUM = 3u << 16,
    SX7A_EDID_CTA_CHECKSUM = 4u << 16,
    SX7A_EDID_BLOCK_ERROR = 5u << 16,
};

typedef struct {
    uint32_t flags;
    uint32_t clock_mhz;
    uint32_t pc;
    uint32_t vic[4];
    uint32_t y420[4];
    /* Three word sizes per CTA rate, then advertised channel limits
     * for PCM, AC-3 and E-AC-3, and the speaker allocation bitmap. */
    uint32_t stereo, channels, speakers;
} SX7Edid;

/* Host-only snapshots. One writer per slot. Readers compare both
 * markers and re-check the first after copying the record. */
typedef struct {
    uint32_t begin;
    SX7Edid caps;
    uint32_t end;
} SX7DdcReport;

static inline void sx7a_report_edid(SX7DdcReport *report, const SX7Edid *caps)
{
    if (report->begin && !memcmp(&report->caps, caps, sizeof(*caps))) {
        return;
    }
    uint32_t tag = report->begin + 1;
    if (!tag) {
        tag = 1;
    }
    __atomic_store_n(&report->begin, tag, __ATOMIC_SEQ_CST);
    report->caps = *caps;
    __atomic_store_n(&report->end, tag, __ATOMIC_RELEASE);
}

static inline void sx7a_add_vic(uint32_t *bits, unsigned vic)
{
    if (vic && vic < 128) {
        bits[vic >> 5] |= 1u << (vic & 31);
    }
}

/* Each short descriptor constrains its own rate/depth combinations.
 * Never promote a depth at one rate to all the other advertised rates.
 * Ignore the reserved all-zero descriptors in the M60-D1 data block. */
static inline void sx7a_edid_audio(SX7Edid *out, const uint8_t *p, unsigned len)
{
    if (len % 3) {
        return;
    }
    for (unsigned j = 0; j < len; j += 3) {
        unsigned format = (p[j] >> 3) & 15;
        unsigned channels = 1 + (p[j] & 7);
        unsigned rates = p[j + 1] & 127;
        if (!rates || (p[j] & 128) || (format != 1 && format != 2 && format != 10)) {
            continue;
        }
        if (format == 1) {
            unsigned depths = p[j + 2] & 7;
            if (!depths) {
                continue;
            }
            if (channels >= 2) {
                for (unsigned k = 0; k < 7; ++k) {
                    if (rates & (1u << k)) {
                        out->stereo |= depths << (3 * k);
                    }
                }
            }
        }
        unsigned shift = format == 1 ? 0 : format == 2 ? 4 : 8;
        if (channels > ((out->channels >> shift) & 15)) {
            out->channels = (out->channels & ~(15u << shift)) | (channels << shift);
        }
    }
}

/* The caller supplies exactly one base block and one CTA extension.
 * Post no partial mode list if either checksum or any length fails.
 * A Y420 capability map indexes the regular short video descriptors,
 * whereas the Y420-only block contains VICs directly. */
static inline bool sx7a_edid_sums(const uint8_t *e)
{
    uint8_t sums[2] = {0};
    for (unsigned i = 0; i < 256; ++i) {
        sums[i / 128] += e[i];
    }
    return !sums[0] && !sums[1];
}

static inline uint32_t sx7a_edid(SX7Edid *out, const uint8_t *e)
{
    memset(out, 0, sizeof(*out));
    out->flags = SX7A_EDID_WRITTEN;
    if (memcmp(e, "\0\xff\xff\xff\xff\xff\xff\0", 8)) {
        out->flags |= SX7A_EDID_HEADER_ERROR;
        return out->flags;
    }
    if (e[126] != 1 || e[128] != 2 || e[129] != 3 || e[130] < 4 || e[130] > 127) {
        out->flags |= SX7A_EDID_LAYOUT_ERROR;
        return out->flags;
    }
    for (unsigned base = 0; base < 256; base += 128) {
        uint8_t sum = 0;
        for (unsigned i = 0; i < 128; ++i) {
            sum += e[base + i];
        }
        if (sum) {
            out->flags |= base ? SX7A_EDID_CTA_CHECKSUM : SX7A_EDID_BASE_CHECKSUM;
            return out->flags;
        }
    }
    unsigned end = 128 + e[130];
    for (unsigned pos = 132; pos < end;) {
        pos += 1 + (e[pos] & 31);
        if (pos > end) {
            out->flags |= SX7A_EDID_BLOCK_ERROR;
            return out->flags;
        }
    }
    out->pc = e[35] | (e[36] << 8);
    for (unsigned i = 38; i < 54; i += 2) {
        /* Standard timings, 1920 pixels wide with a 16:9 aspect ratio. */
        if (e[i] == 209 && e[i + 1] == (0xc0 | 40)) {
            out->pc |= 1u << 16;
        } else if (e[i] == 209 && e[i + 1] == (0xc0 | 60)) {
            out->pc |= 1u << 17;
        }
    }
    if (e[131] & 64) {
        /* Basic audio includes 16-bit stereo at 32, 44.1 and 48 kHz. */
        out->flags |= SX7A_EDID_BASIC_AUDIO;
        out->stereo = 1u | (1u << 3) | (1u << 6);
        out->channels = 2;
    }
    if (e[131] & 32) {
        out->flags |= SX7A_EDID_Y444;
    }
    if (e[131] & 16) {
        out->flags |= SX7A_EDID_Y422;
    }
    uint8_t order[123];
    unsigned count = 0, legacy = 0, forum = 0;
    const uint8_t *map = NULL;
    unsigned bytes = 0;
    for (unsigned i = 132; i < end;) {
        unsigned tag = e[i] >> 5, len = e[i] & 31;
        const uint8_t *p = e + i + 1;
        i += len + 1;
        if (tag == 1) {
            sx7a_edid_audio(out, p, len);
        } else if (tag == 4 && len == 3) {
            out->speakers |= p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
        } else if (tag == 2) {
            for (unsigned j = 0; j < len; ++j) {
                unsigned vic = p[j];
                if (vic >= 129 && vic <= 192) {
                    vic -= 128;
                }
                order[count++] = vic;
                sx7a_add_vic(out->vic, vic);
            }
        } else if (tag == 3 && len >= 6 && !memcmp(p, "\x03\x0c\0", 3)) {
            /* DC_30 and DC_Y444 are in the HDMI VSDB. The latter only
             * extends a depth already offered for RGB. */
            if (p[5] & 16) {
                out->flags |= SX7A_EDID_RGB10;
                if (p[5] & 8) {
                    out->flags |= SX7A_EDID_Y444_10;
                }
            }
            if (len >= 7) {
                legacy = 5u * p[6];
            }
        } else if (tag == 3 && len >= 5 && !memcmp(p, "\xd8\x5d\xc4", 3)) {
            forum = 5u * p[4];
            if (len >= 6 && (p[5] & 128)) {
                out->flags |= SX7A_EDID_SCDC;
            }
            if (len >= 7 && (p[6] & 1)) {
                out->flags |= SX7A_EDID_Y420_10;
            }
        } else if (tag == 7 && len) {
            if (p[0] == 14) {
                for (unsigned j = 1; j < len; ++j) {
                    sx7a_add_vic(out->y420, p[j]);
                }
            } else if (p[0] == 15) {
                map = p + 1;
                bytes = len - 1;
            } else if (p[0] == 6 && len >= 3) {
                if (p[1] & 4) {
                    out->flags |= SX7A_EDID_PQ;
                }
                if (p[1] & 8) {
                    out->flags |= SX7A_EDID_HLG;
                }
                if (p[2] & 1) {
                    out->flags |= SX7A_EDID_HDR_TYPE1;
                }
            }
        }
    }
    if (map) {
        for (unsigned i = 0; i < count; ++i) {
            if (!bytes || (i / 8 < bytes && (map[i / 8] & (1u << (i & 7))))) {
                sx7a_add_vic(out->y420, order[i]);
            }
        }
    }
    out->clock_mhz = forum ? forum : legacy;
    if (out->vic[97 / 32] & (1u << (97 % 32))) {
        out->flags |= SX7A_EDID_UHD60;
    }
    if (out->y420[97 / 32] & (1u << (97 % 32))) {
        out->flags |= SX7A_EDID_UHD60_420;
    }
    if (out->vic[63 / 32] & (1u << (63 % 32))) {
        out->flags |= SX7A_EDID_1080_120;
    }
    out->flags |= SX7A_EDID_VALID;
    return out->flags;
}

#endif
