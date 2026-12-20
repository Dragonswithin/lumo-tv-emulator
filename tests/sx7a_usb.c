/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stddef.h>
#include "../hardware/lumo-usb.h"

uint8_t *sx7a_usb_page;

int main(void)
{
    _Alignas(8) uint8_t video[SX7A_USB_OFFSET + 16 + 2 * SX7A_USB_STRIDE] = {0};
    uint32_t *version = (uint32_t *)(video + SX7A_USB_OFFSET);
    assert(offsetof(SX7AUsbReads, sequence) == 40 && sizeof(SX7AUsbReads) == 128);
    sx7a_usb_observe(video);
    assert(!sx7a_usb_page && !version[1]);
    sx7a_usb_read("external0", 0, 512);
    version[0] = SX7A_USB_V1;
    sx7a_usb_observe(video);
    assert(version[1] == version[0]);
    SX7AUsbReads *a = (SX7AUsbReads *)sx7a_usb_page;
    SX7AUsbReads *b = (SX7AUsbReads *)(sx7a_usb_page + SX7A_USB_STRIDE);
    sx7a_usb_read("external0", 0, 512);
    assert(!a->commands);
    a->root = 4096;
    a->first = 8192;
    a->first_size = 1501;
    a->second = 12288;
    a->second_size = 8;
    *b = *a;
    sx7a_usb_read(NULL, 0, 512);
    sx7a_usb_read("external2", 0, 512);
    sx7a_usb_read("external0", UINT64_MAX, 512);
    sx7a_usb_read("external0", 0, 17);
    assert(!a->sequence && !b->sequence);
    sx7a_usb_read("external0", 0, 1024);
    sx7a_usb_read("external0", 8, 4096);
    assert(a->commands == 2 && a->bytes == 5120 && a->mbr == 512 && a->directory == 4096);
    assert(!a->data[0] && !a->data[1]);
    sx7a_usb_read("external0", 18, 512);
    assert(a->data[0] == 477 && !a->prefix[0]);
    sx7a_usb_read("external0", 15, 1024);
    assert(a->directory == 4608 && a->data[0] == 989 && a->prefix[0] == 512);
    sx7a_usb_read("external0", 16, 512);
    assert(a->data[0] == 1501 && a->prefix[0] == 512);
    assert(a->flags == SX7A_USB_EXACT && a->unique[0] == 989);
    /* Filling the middle gap must account for the previously read tail. */
    sx7a_usb_read("external0", 17, 512);
    assert(a->unique[0] == 1501 && a->prefix[0] == 1501);
    sx7a_usb_read("external0", 17, 4096);
    assert(a->data[0] == 3002 && a->prefix[0] == 1501 && a->unique[0] == 1501);
    assert(a->data[1] == 8 && a->prefix[1] == 8 && a->unique[1] == 8 && a->sequence == 14);
    sx7a_usb_read("external1", 24, 512);
    assert(b->commands == 1 && b->bytes == 512 && b->unique[1] == 8 && !b->data[0]);
    assert(a->commands == 7);

    /* A new insertion clears the old marks even with the same layout. */
    *a = (SX7AUsbReads){.root = 4096, .first = 8192, .first_size = 1501};
    sx7a_usb_read("external0", 16, 512);
    assert(a->unique[0] == 512 && a->prefix[0] == 512);
    /* Read a file backwards across bitmap bytes, with one partial sector. */
    *a = (SX7AUsbReads){.root = 4096, .first = 8192, .first_size = 17 * 512 + 1};
    for (int i = 17; i >= 0; --i) {
        sx7a_usb_read("external0", 16 + i, 512);
        sx7a_usb_read("external0", 16 + i, 512);
        assert(a->unique[0] == (17u - i) * 512 + 1 && a->data[0] == 2 * a->unique[0]);
        assert(a->prefix[0] == (i ? 0 : a->first_size));
    }
    *a = (SX7AUsbReads){.root = 4096, .first = 8192, .first_size = SX7A_USB_LIMIT};
    sx7a_usb_read("external0", 16 + SX7A_USB_LIMIT / 512 - 1, 512);
    assert(a->unique[0] == 512 && !a->prefix[0]);
    *a = (SX7AUsbReads){.root = 4096, .first = 8193, .first_size = 1000};
    sx7a_usb_read("external0", 16, 512);
    assert(!a->flags && a->data[0] == 511 && a->prefix[0] == 511);
    return 0;
}
