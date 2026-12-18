/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional USB navigation keys and SX7A volume controls.
 * Poll and report callbacks run under the QEMU device lock. The host bridge
 * has four single-writer bytes. It is never mapped into guest memory. */
#ifndef LUMO_SX7_KEYS_H
#define LUMO_SX7_KEYS_H

#include "hw/misc/lumo-bus.h"
#include "standard-headers/linux/input-event-codes.h"
#include "ui/input.h"

enum { ARROW_REQUEST, ARROW_POLLING, ARROW_DOWN, ARROW_UP };

typedef struct {
    uint8_t *link;
    QEMUTimer *timer;
    uint8_t request;
    bool held, read;
} SX7Keys;

static void arrow_tick(void *opaque)
{
    SX7Keys *keys = opaque;
    static const unsigned linux_keys[] = {
        0, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
#ifdef LUMO_SX7A_488
        KEY_VOLUMEUP, KEY_VOLUMEDOWN,
#endif
    };
    uint8_t request = qatomic_load_acquire(&keys->link[ARROW_REQUEST]);
    unsigned direction = request & 7;
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    if (keys->held) {
        keys->held = false;
        qemu_input_event_send_key_linux(NULL, linux_keys[keys->request & 7], false);
        qemu_input_event_sync();
    } else if (request != keys->request && direction && direction < ARRAY_SIZE(linux_keys) &&
               qatomic_read(&keys->link[ARROW_POLLING])) {
        keys->held = true;
        keys->read = false;
        keys->request = request;
        qemu_input_event_send_key_linux(NULL, linux_keys[direction], true);
        qemu_input_event_sync();
    }
    timer_mod(keys->timer, now + (keys->held ? 95 : 10));
}

static void arrow_init(SX7Keys *keys)
{
    if (object_resolve_path("/objects/sx7keys", NULL)) {
        keys->link = sx7_backend("/objects/sx7keys", MiB);
        keys->timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, arrow_tick, keys);
        timer_mod(keys->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 10);
    }
}

static void arrow_report(SX7Keys *keys, const uint8_t *buf, int length)
{
    /* Mark a transfer only after the guest requested the interrupt endpoint
     * and the matching HID report was copied into a USB packet. */
    static const uint8_t usage[] = {
        0, 0x52, 0x51, 0x50, 0x4f,
#ifdef LUMO_SX7A_488
        0x80, 0x81,
#endif
    };
    static const uint8_t neutral[8];
    if (!keys->link || !keys->request || length != 8) {
        return;
    }
    if (buf[2] == usage[keys->request & 7]) {
        keys->read = true;
        qatomic_store_release(&keys->link[ARROW_DOWN], keys->request);
    } else if (!keys->held && keys->read && !memcmp(buf, neutral, sizeof(neutral))) {
        keys->read = false;
        qatomic_store_release(&keys->link[ARROW_UP], keys->request);
    }
}

#endif
