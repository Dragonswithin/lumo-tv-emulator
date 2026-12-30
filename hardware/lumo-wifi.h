/* SPDX-License-Identifier: GPL-2.0-or-later */
/* BCDC control messages for one virtual open access point on channel 6. */
#ifndef SX7_WIFI_H
#define SX7_WIFI_H
#include "lumo-net.h"
#include "lumo-bluetooth.h"

#define SX7_WIFI_EVENTS 8

typedef struct {
    SX7Net *link;
    bool up, associated;
    unsigned joining;
    unsigned head, count;
    uint8_t mask[128];
    SX7Packet events[SX7_WIFI_EVENTS];
    unsigned reply_size;
    uint8_t reply[8208];
} SX7Wifi;

/* A USB reset reaches both functions of the same module. Unlike HCI
 * Reset (0x0c03), it loses the WLAN association, queued control replies,
 * events and received frames. The virtual access point and the counters
 * outlive it. Publish the count last so a lab can detect even a reset
 * followed by a new association between two observations. */
static inline void sx7_radio_reset(SX7Wifi *w, SX7Bluetooth *bt)
{
    SX7Net *link = w->link;
    *w = (SX7Wifi){ .link = link };
    sx7_drain(&link->to_device);
    link->associated = 0;
    link->bluetooth.configured = 0;
    sx7_bt_reset(bt, &link->bluetooth);
    qatomic_store_release(&link->resets, link->resets + 1);
}

static const uint8_t wifi_address[6] = { 0x02, 0x57, 0x07, 0x21, 0x05, 0x01 };

static const uint8_t wifi_bssid[6] = { 0x02, 0x57, 0x07, 0x21, 0x05, 0x02 };
static const char wifi_ssid[] = "SX7A Lab";
static const uint8_t wifi_rates[] = { 0x82, 0x84, 0x8b, 0x96, 12, 24, 48, 108 };

/* Version 109 bss_info. The ARM ABI pads the rateset, IE length and SNR. */
static unsigned sx7_wifi_bss(uint8_t *b)
{
    uint8_t *ie = b + 128;
    *ie++ = 0; /* SSID */
    *ie++ = sizeof(wifi_ssid) - 1;
    memcpy(ie, wifi_ssid, sizeof(wifi_ssid) - 1);
    ie += sizeof(wifi_ssid) - 1;
    *ie++ = 1; /* Supported rates */
    *ie++ = sizeof(wifi_rates);
    memcpy(ie, wifi_rates, sizeof(wifi_rates));
    ie += sizeof(wifi_rates);
    *ie++ = 3; /* DS parameter set */
    *ie++ = 1;
    *ie++ = 6;
    stl_le_p(b, 109);
    stl_le_p(b + 4, ie - b);
    memcpy(b + 8, wifi_bssid, 6);
    stw_le_p(b + 14, 100);
    stw_le_p(b + 16, 1); /* infrastructure, open */
    b[18] = sizeof(wifi_ssid) - 1;
    memcpy(b + 19, wifi_ssid, b[18]);
    stl_le_p(b + 52, sizeof(wifi_rates));
    memcpy(b + 56, wifi_rates, sizeof(wifi_rates));
    stw_le_p(b + 72, 0x1006); /* 2.4 GHz, 20 MHz, channel 6 */
    b[76] = 1;
    stw_le_p(b + 78, (uint16_t)-42);
    b[80] = (uint8_t)-91;
    b[88] = 6;
    stw_le_p(b + 116, 128);
    stl_le_p(b + 120, ie - b - 128);
    stw_le_p(b + 124, 49);
    return ie - b;
}

/* Events travel over the bulk-in endpoint before ordinary Ethernet frames.
 * The event header is network order. Its optional scan body is little endian. */
static void sx7_wifi_event(SX7Wifi *w, unsigned type, unsigned status, unsigned sync)
{
    if (w->count == SX7_WIFI_EVENTS) {
        w->link->missed++;
        return;
    }
    SX7Packet *event = &w->events[(w->head + w->count++) % SX7_WIFI_EVENTS];
    uint8_t *frame = event->bytes;
    memset(frame, 0, sizeof(event->bytes));
    memcpy(frame, wifi_address, 6);
    memcpy(frame + 6, wifi_bssid, 6);
    stw_be_p(frame + 12, 0x886c);
    stw_be_p(frame + 14, 0x8001);
    memcpy(frame + 19, "\x00\x10\x18", 3);
    stw_be_p(frame + 22, 1);
    stw_be_p(frame + 24, 2);
    stw_be_p(frame + 26, type == 16 && w->associated);
    stl_be_p(frame + 28, type);
    stl_be_p(frame + 32, status);
    memcpy(frame + 48, wifi_bssid, 6);
    memcpy(frame + 54, "mlan0", 5);
    unsigned payload = 0;
    if (type == 69 && status == 8) {
        uint8_t *result = frame + 72;
        payload = 12 + sx7_wifi_bss(result + 12);
        stl_le_p(result, payload);
        stl_le_p(result + 4, 109);
        stw_le_p(result + 8, sync);
        stw_le_p(result + 10, 1);
    }
    stl_be_p(frame + 44, payload);
    stw_be_p(frame + 16, 56 + payload);
    event->size = 72 + payload;
}

static void sx7_wifi_associate(SX7Wifi *w, const uint8_t *ssid, unsigned size)
{
    if (!sx7_connected(w->link) ||
            size < 4 + sizeof(wifi_ssid) - 1 || ldl_le_p(ssid) != sizeof(wifi_ssid) - 1 ||
            memcmp(ssid + 4, wifi_ssid, sizeof(wifi_ssid) - 1)) {
        sx7_wifi_event(w, 0, 3, 0); /* no such network */
        return;
    }
    /* Complete association asynchronously. The driver must first receive
     * the command response and arm its connection event handler. */
    w->joining = 45;
}

static void sx7_wifi_tick(SX7Wifi *w)
{
    if (!sx7_connected(w->link)) {
        sx7_drain(&w->link->to_device);
        if (w->associated || w->joining) {
            w->associated = false;
            w->link->associated = 0;
            sx7_wifi_event(w, w->joining ? 0 : 16, w->joining ? 3 : 0, 0);
            w->joining = 0;
        }
        return;
    }
    if (w->joining && !--w->joining) {
        /* A frame queued while disconnected belongs to no association. */
        sx7_drain(&w->link->to_device);
        w->associated = true;
        w->link->associated = 1;
        sx7_wifi_event(w, 0, 0, 0);
        sx7_wifi_event(w, 16, 0, 0);
    }
}

static bool sx7_wifi_receive(SX7Wifi *w, SX7Packet *frame)
{
    /* USB can poll before the next radio tick observes a carrier loss.
     * Control events still use their separate FIFO. */
    return w->associated && sx7_connected(w->link) && sx7_dequeue(&w->link->to_device, frame);
}

static int sx7_wifi_set(SX7Wifi *w, unsigned cmd, const uint8_t *arg, unsigned size)
{
    switch (cmd) {
    case 2:
        w->up = true;
        break;
    case 3:
    case 52: /* disassociate */
        if (cmd == 3) {
            w->up = false;
        }
        w->joining = 0;
        sx7_drain(&w->link->to_device);
        if (w->associated) {
            w->associated = false;
            sx7_wifi_event(w, 16, 0, 0);
        }
        break;
    case 26:
        sx7_wifi_associate(w, arg, size);
        break;
    case 50:
        /* A single channel numbered -1 asks to abort a scan. */
        if (size < 66 || lduw_le_p(arg + 64) != 0xffff) {
            w->link->scans++;
            sx7_wifi_event(w, 26, 0, 0);
        }
        break;
    case 263: {
        const uint8_t *end = memchr(arg, 0, size);
        if (!end) {
            return -2;
        }
        const char *name = (const char *)arg;
        const uint8_t *body = end + 1;
        unsigned length = size - (body - arg);
        if (!strcmp(name, "escan")) {
            if (length < 8) {
                return -2;
            }
            unsigned sync = lduw_le_p(body + 6);
            if (lduw_le_p(body + 4) == 1) {
                w->link->scans++;
                if (sx7_connected(w->link)) {
                    sx7_wifi_event(w, 69, 8, sync);
                }
                sx7_wifi_event(w, 69, 0, sync);
            } else {
                sx7_wifi_event(w, 69, 4, sync);
            }
        } else if (!strcmp(name, "join")) {
            sx7_wifi_associate(w, body, length);
        } else if (!strcmp(name, "bsscfg:join") && length >= 4) {
            sx7_wifi_associate(w, body + 4, length - 4);
        } else if (!strcmp(name, "event_msgs")) {
            memcpy(w->mask, body, MIN(length, sizeof(w->mask)));
        }
        break;
    }
    }
    w->link->associated = w->associated;
    return 0;
}

static int sx7_wifi_get(SX7Wifi *w, unsigned cmd, const uint8_t *arg,
                        unsigned size, uint8_t *out)
{
    uint32_t value = 0;
    switch (cmd) {
    case 0: value = 0x14e46c77; break;
    case 1: value = 2; break;
    case 12: value = 108; break;
    case 19: value = 1; break;
    case 23:
        if (!w->associated) {
            return -28;
        }
        memcpy(out, wifi_bssid, 6);
        return 0;
    case 25:
        if (w->associated) {
            stl_le_p(out, sizeof(wifi_ssid) - 1);
            memcpy(out + 4, wifi_ssid, sizeof(wifi_ssid) - 1);
        }
        return 0;
    case 29:
        stl_le_p(out, 6);
        stl_le_p(out + 4, 6);
        return 0;
    case 39: value = 11; break;
    case 51:
        stl_le_p(out, sx7_connected(w->link) ? 12 + sx7_wifi_bss(out + 12) : 12);
        stl_le_p(out + 4, 109);
        stl_le_p(out + 8, sx7_connected(w->link));
        return 0;
    case 75: value = 100; break;
    case 77: value = 1; break;
    case 98:
        stl_le_p(out, 0x14e4);
        stl_le_p(out + 4, 0x0bdc);
        stl_le_p(out + 12, 2);
        stl_le_p(out + 16, 42);
        stl_le_p(out + 40, 3);
        stl_le_p(out + 44, 43569);
        stl_le_p(out + 48, 11);
        return 0;
    case 114:
        stl_le_p(out, sizeof(wifi_rates));
        memcpy(out + 4, wifi_rates, sizeof(wifi_rates));
        return 0;
    case 127: value = -42; break;
    case 136:
        if (!w->associated) {
            return -28;
        }
        stl_le_p(out, 4 + sx7_wifi_bss(out + 4));
        return 0;
    case 137:
        stl_le_p(out, w->link->rx);
        stl_le_p(out + 8, w->link->tx);
        stl_le_p(out + 12, w->link->missed);
        return 0;
    case 141: value = 2; break;
    case 135: value = -91; break;
    case 140:
        stl_le_p(out, 1);
        stl_le_p(out + 4, 2);
        return 0;
    case 180: out[0] = 'n'; return 0;
    case 217:
        stl_le_p(out, 11);
        for (int i = 1; i <= 11; i++) {
            stl_le_p(out + 4 * i, i);
        }
        return 0;
    case 262: {
        const char *name = (const char *)arg;
        if (!memchr(name, 0, size)) {
            return -2;
        }
        if (!strcmp(name, "cur_etheraddr") || !strcmp(name, "perm_etheraddr")) {
            memcpy(out, wifi_address, 6);
        } else if (!strcmp(name, "ver")) {
            strcpy((char *)out, "wl0: SX7A virtual wireless version 7.0\n");
        } else if (!strcmp(name, "cap")) {
            strcpy((char *)out, "sta 11n ");
        } else if (!strcmp(name, "chanspecs")) {
            stl_le_p(out, 11);
            for (int i = 1; i <= 11; i++) {
                stl_le_p(out + 4 * i, 0x1000 + i);
            }
        } else if (!strcmp(name, "chanspec")) {
            stl_le_p(out, 0x1006);
        } else if (!strcmp(name, "country")) {
            memcpy(out, "US\0\0\0\0\0\0US", 10);
        } else if (!strcmp(name, "event_msgs")) {
            memcpy(out, w->mask, sizeof(w->mask));
        } else if (!strcmp(name, "bss")) {
            stl_le_p(out, w->up);
        } else if (!strcmp(name, "assoc_info")) {
            stl_le_p(out, 4 + 2 + sizeof(wifi_ssid) - 1 + 2 + sizeof(wifi_rates));
            stl_le_p(out + 4, 6 + 2 + sizeof(wifi_rates));
        } else if (!strcmp(name, "assoc_req_ies") || !strcmp(name, "assoc_resp_ies")) {
            if (!strcmp(name, "assoc_req_ies")) {
                out[1] = sizeof(wifi_ssid) - 1;
                memcpy(out + 2, wifi_ssid, sizeof(wifi_ssid) - 1);
                out += 2 + sizeof(wifi_ssid) - 1;
            }
            out[0] = 1;
            out[1] = sizeof(wifi_rates);
            memcpy(out + 2, wifi_rates, sizeof(wifi_rates));
        } else if (strcmp(name, "mpc") && strcmp(name, "toe_ol") && strcmp(name, "wowl_clear") &&
                   strcmp(name, "wsec") && strcmp(name, "wpa_auth") &&
                   strcmp(name, "roam_off") && strcmp(name, "bcmerror")) {
            return -23;
        }
        return 0;
    }
    case 21: case 37: case 85: case 107: case 117: case 133: break;
    default: return -23;
    }
    stl_le_p(out, value);
    return 0;
}

static void sx7_wifi_command(SX7Wifi *w, const uint8_t *data, unsigned length)
{
    unsigned cmd = ldl_le_p(data);
    unsigned size = ldl_le_p(data + 4) & 0xffff;
    unsigned flags = ldl_le_p(data + 8);
    int error = 0;
    memset(w->reply, 0, sizeof(w->reply));
    stl_le_p(w->reply, cmd);
    size = MIN(size, sizeof(w->reply) - 16);
    if (cmd == 262 || (cmd != 263 && !(flags & 2))) {
        error = sx7_wifi_get(w, cmd, data + 16, length - 16, w->reply + 16);
    } else {
        error = sx7_wifi_set(w, cmd, data + 16, length - 16);
        size = 0;
    }
    stl_le_p(w->reply + 4, size);
    stl_le_p(w->reply + 8, error ? flags | 1 : flags);
    stl_le_p(w->reply + 12, error);
    w->reply_size = size + 16;
}
#endif
