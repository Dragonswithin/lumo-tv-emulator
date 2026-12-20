/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host observations of completed reads from the two synthetic FAT32 sticks.
 * The desktop describes three byte ranges while the socket is disconnected.
 * Only disk offsets, lengths and aggregate counts are shared. No payloads
 * or filenames go into the report. */
#ifndef LUMO_USB_H
#define LUMO_USB_H

#include <stdint.h>
#include <string.h>

#define SX7A_USB_OFFSET 0x6800u
#define SX7A_USB_V1 0x31425355u
#define SX7A_USB_STRIDE 128u
/* Each file in sim/usb_media.py starts at a cluster boundary. The largest
 * update allowed by sim/firmware.py is one GiB. */
#define SX7A_USB_LIMIT (1u << 30)
#define SX7A_USB_EXACT 1u

extern uint8_t *sx7a_usb_page;

typedef struct {
    uint64_t root, first, first_size, second, second_size;
    uint32_t sequence, flags;
    uint64_t commands, bytes, mbr, directory, data[2], prefix[2], unique[2];
} SX7AUsbReads;
_Static_assert(sizeof(SX7AUsbReads) == SX7A_USB_STRIDE, "Unexpected USB report layout");

static inline void sx7a_usb_observe(uint8_t *video)
{
    uint32_t *version = (uint32_t *)(video + SX7A_USB_OFFSET);
    if (version[0] == SX7A_USB_V1) {
        sx7a_usb_page = video + SX7A_USB_OFFSET + 16;
        version[1] = SX7A_USB_V1;
    }
}

/* Total byte counts include rereads. */
static inline uint64_t sx7a_usb_intersection(uint64_t start, uint64_t end,
                                             uint64_t base, uint64_t size)
{
    if (end <= base || size > UINT64_MAX - base || start >= base + size) {
        return 0;
    }
    uint64_t lo = start > base ? start - base : 0;
    uint64_t hi = end < base + size ? end - base : size;
    return hi - lo;
}

/* One private bit per file sector, never copied to the observation page.
 * The final sector can include padding outside the file. Count just its
 * valid bytes. On filling a gap the prefix can jump over earlier reads. */
static inline void sx7a_usb_file(SX7AUsbReads *r, unsigned i, uint8_t *seen,
                                  uint64_t start, uint64_t end, uint64_t base, uint64_t size)
{
    uint64_t bytes = sx7a_usb_intersection(start, end, base, size);
    if (!bytes) {
        return;
    }
    r->data[i] += bytes;
    uint64_t lo = start > base ? start - base : 0;
    if (!(r->flags & SX7A_USB_EXACT)) {
        if (lo <= r->prefix[i] && lo + bytes > r->prefix[i]) {
            r->prefix[i] = lo + bytes;
        }
        return;
    }
    for (uint64_t at = lo; at < lo + bytes; at += 512) {
        unsigned sector = at / 512;
        uint8_t mask = 1u << (sector % 8);
        if (!(seen[sector / 8] & mask)) {
            seen[sector / 8] |= mask;
            r->unique[i] += size - at < 512 ? size - at : 512;
        }
    }
    while (r->prefix[i] < size) {
        unsigned sector = r->prefix[i] / 512;
        if (!(seen[sector / 8] & (1u << (sector % 8)))) {
            break;
        }
        uint64_t left = size - r->prefix[i];
        r->prefix[i] += left < 512 ? left : 512;
    }
}

static inline void sx7a_usb_read(const char *id, uint64_t lba, uint64_t bytes)
{
    if (!sx7a_usb_page || !id || !bytes || bytes % 512 ||
        lba > (UINT64_MAX - bytes) / 512) {
        return;
    }
    unsigned port = !strcmp(id, "external0") ? 0 : !strcmp(id, "external1") ? 1 : 2;
    if (port >= 2) {
        return;
    }
    SX7AUsbReads *r = (SX7AUsbReads *)(sx7a_usb_page + port * SX7A_USB_STRIDE);
    if (!r->root) {
        return;
    }
    uint64_t start = lba * 512, end = start + bytes;
    __atomic_add_fetch(&r->sequence, 1, __ATOMIC_ACQ_REL);
    /* One producer (USB storage completion) per socket. The host clears
     * the slot between insertions. Only touch the bitmap pages in use. */
    static uint8_t seen[2][2][SX7A_USB_LIMIT / 4096];
    if (!r->commands && r->first_size <= SX7A_USB_LIMIT && r->second_size <= SX7A_USB_LIMIT &&
        !((r->first | r->second) & 511)) {
        memset(seen[port][0], 0, (r->first_size + 4095) / 4096);
        memset(seen[port][1], 0, (r->second_size + 4095) / 4096);
        r->flags = SX7A_USB_EXACT;
    }
    r->commands++;
    r->bytes += bytes;
    r->mbr += sx7a_usb_intersection(start, end, 0, 512);
    r->directory += sx7a_usb_intersection(start, end, r->root, 4096);
    sx7a_usb_file(r, 0, seen[port][0], start, end, r->first, r->first_size);
    sx7a_usb_file(r, 1, seen[port][1], start, end, r->second, r->second_size);
    __atomic_add_fetch(&r->sequence, 1, __ATOMIC_RELEASE);
}

#endif
