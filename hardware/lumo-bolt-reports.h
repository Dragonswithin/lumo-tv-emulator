/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Original report descriptors for the four-interface receiver fixture.
 * Each interface uses unnumbered reports. The layouts are lab assumptions,
 * independent of any proprietary receiver protocol. */
#ifndef LUMO_BOLT_REPORTS_H
#define LUMO_BOLT_REPORTS_H

#include <stdint.h>

/* Boot keyboard. Eight modifiers, one reserved byte and six key slots.
 * Output bits 0..4 select Num, Caps, Scroll, Compose and Kana LEDs. */
static const uint8_t bolt_keyboard[] = {
    0x05, 1, 0x09, 6, 0xa1, 1,                       /* Keyboard */
    0x05, 7, 0x19, 0xe0, 0x29, 0xe7,
    0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
    0x75, 8, 0x95, 1, 0x81, 1,
    0x19, 0, 0x29, 101, 0x25, 101, 0x95, 6, 0x81, 0,
    0x05, 8, 0x19, 1, 0x29, 5, 0x25, 1,
    0x75, 1, 0x95, 5, 0x91, 2,
    0x75, 3, 0x95, 1, 0x91, 1,
    0xc0
};

/* Five buttons followed by signed 16-bit X, Y and wheel deltas. Put only
 * the wheel and its Resolution Multiplier inside the logical collection
 * (USB HID Usage Tables 4.3.1). The one-byte feature defaults to zero
 * for whole detents. A host writing one requests 120 steps per detent. */
static const uint8_t bolt_mouse[] = {
    0x05, 1, 0x09, 2, 0xa1, 1,                       /* Mouse */
    0x09, 1, 0xa1, 0,                                /* Pointer */
    0x05, 9, 0x19, 1, 0x29, 5,
    0x15, 0, 0x25, 1, 0x75, 1, 0x95, 5, 0x81, 2,
    0x75, 3, 0x95, 1, 0x81, 1,
    0x05, 1, 0x09, 0x30, 0x09, 0x31,
    0x16, 0, 0x80, 0x26, 0xff, 0x7f, 0x75, 16, 0x95, 2, 0x81, 6,
    0x09, 0x38, 0xa1, 2,                             /* Wheel */
    0x09, 0x48, 0x15, 0, 0x25, 1, 0x35, 1, 0x45, 120,
    0x75, 8, 0x95, 1, 0xb1, 2,
    0x35, 0, 0x45, 0,                                /* reset physical range */
    0x09, 0x38, 0x16, 0, 0x80, 0x26, 0xff, 0x7f, 0x75, 16, 0x81, 6,
    0xc0, 0xc0, 0xc0
};

/* Consumer Control. One usage at a time, zero releases the key. */
static const uint8_t bolt_consumer[] = {
    0x05, 0x0c, 0x09, 1, 0xa1, 1,
    0x19, 0, 0x2a, 0xff, 3, 0x15, 0, 0x26, 0xff, 3,
    0x75, 16, 0x95, 1, 0x81, 0, 0xc0
};

/* A lab-only vendor feature byte. No input report or control usages. */
static const uint8_t bolt_aux[] = {
    0x06, 0, 0xff, 0x09, 1, 0xa1, 1, 0x09, 2,
    0x15, 0, 0x26, 0xff, 0, 0x75, 8, 0x95, 1, 0xb1, 2, 0xc0
};

#endif
