/* SPDX-License-Identifier: GPL-2.0-or-later */
/* M60-D1 internal Broadcom combo module, in its running USB configuration.
 * The Bluetooth interfaces and the WLAN adapter share a single USB address.
 * No pass-through to the host's wireless hardware. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/guest-random.h"
#include "qemu/module.h"
#include "hw/usb/usb.h"
#include "desc.h"
#define LUMO_SX7A_488 1
#include "hw/misc/lumo-bus.h"
#include "hw/misc/lumo-wifi.h"
#include "hw/misc/lumo-hci.h"

#define TYPE_SX7_WIFI "sx7-wifi"
OBJECT_DECLARE_SIMPLE_TYPE(SX7WifiDevice, SX7_WIFI)

struct SX7WifiDevice {
    USBDevice parent_obj;
    QEMUTimer *timer;
    SX7Wifi radio;
    SX7Bluetooth bt;
    SX7HciPort port;
};

static const USBDescStrings wifi_strings = {
    [1] = "SX7A",
    [2] = "Virtual wireless adapter",
    [3] = "SX7A-LAB-01",
    [4] = "Virtual BCM43569",
    [5] = "Bluetooth",
    [6] = "Bluetooth USB interface",
};

enum { BT_INTERRUPT = 1, WLAN_INTERFACE = 2, WLAN_BULK = 4 };

/* The high-speed fields match the TV's device and configuration
 * descriptors. Linux also requests the other-speed qualifier. Model the
 * full-speed companion with 64-byte bulk transfers and 1 ms polling. */
static const uint8_t voice_bytes[] = { 0, 9, 17, 25, 33, 49 };

typedef struct {
    USBDescDevice device;
    USBDescConfig config;
    USBDescIfaceAssoc group;
    USBDescIface bt[1 + ARRAY_SIZE(voice_bytes)], wifi;
    USBDescEndpoint hci[3], voice[ARRAY_SIZE(voice_bytes)][2], wlan[2];
} SX7RadioDescriptors;

static SX7RadioDescriptors high_speed, full_speed;

static void radio_descriptors(SX7RadioDescriptors *d, bool high)
{
    unsigned bulk = high ? 512 : 64;
    d->device = (USBDescDevice){
        .bcdUSB = 0x0210, .bDeviceClass = 0xef, .bDeviceSubClass = 2,
        .bDeviceProtocol = 1, .bMaxPacketSize0 = 64, .bNumConfigurations = 1,
        .confs = &d->config,
    };
    d->config = (USBDescConfig){
        .bConfigurationValue = 1, .bNumInterfaces = 3,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_WAKEUP, .bMaxPower = 250,
        .nif_groups = 1, .if_groups = &d->group, .nif = 1, .ifs = &d->wifi,
    };
    d->group = (USBDescIfaceAssoc){
        .bFirstInterface = 0, .bInterfaceCount = 2, .bFunctionClass = 0xe0,
        .bFunctionSubClass = 1, .bFunctionProtocol = 1, .iFunction = 5,
        .nif = ARRAY_SIZE(d->bt), .ifs = d->bt,
    };
    d->bt[0] = (USBDescIface){
        .bInterfaceNumber = 0, .bNumEndpoints = 3, .bInterfaceClass = 0xe0,
        .bInterfaceSubClass = 1, .bInterfaceProtocol = 1, .iInterface = 6, .eps = d->hci,
    };
    d->hci[0] = (USBDescEndpoint){
        .bEndpointAddress = USB_DIR_IN | BT_INTERRUPT, .bmAttributes = USB_ENDPOINT_XFER_INT,
        .wMaxPacketSize = 16, .bInterval = high ? 4 : 1,
    };
    d->wifi = (USBDescIface){
        .bInterfaceNumber = WLAN_INTERFACE, .bNumEndpoints = 2, .bInterfaceClass = 0xff,
        .bInterfaceSubClass = 2, .bInterfaceProtocol = 0xff, .iInterface = 2, .eps = d->wlan,
    };
    for (unsigned i = 0; i < 2; i++) {
        unsigned dir = i ? USB_DIR_OUT : USB_DIR_IN;
        d->hci[i + 1] = (USBDescEndpoint){
            .bEndpointAddress = dir | 2, .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = bulk,
        };
        d->wlan[i] = (USBDescEndpoint){
            .bEndpointAddress = dir | WLAN_BULK, .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = bulk,
        };
    }
    /* Voice alternates change both isochronous endpoints together.
     * Alternate zero reserves no bandwidth. No voice channel is opened. */
    for (unsigned i = 0; i < ARRAY_SIZE(voice_bytes); i++) {
        d->bt[i + 1] = (USBDescIface){
            .bInterfaceNumber = 1, .bAlternateSetting = i, .bNumEndpoints = 2,
            .bInterfaceClass = 0xe0, .bInterfaceSubClass = 1, .bInterfaceProtocol = 1,
            .iInterface = 6, .eps = d->voice[i],
        };
        d->voice[i][0] = (USBDescEndpoint){
            .bEndpointAddress = USB_DIR_IN | 3, .bmAttributes = USB_ENDPOINT_XFER_ISOC,
            .wMaxPacketSize = voice_bytes[i], .bInterval = high ? 8 : 1,
        };
        d->voice[i][1] = d->voice[i][0];
        d->voice[i][1].bEndpointAddress = USB_DIR_OUT | 3;
    }
}

static const USBDesc wifi_desc = {
    .id = { .idVendor = 0x0a5c, .idProduct = 0x0bdc, .bcdDevice = 0x0001,
            .iManufacturer = 1, .iProduct = 4, .iSerialNumber = 3 },
    .high = &high_speed.device, .full = &full_speed.device, .str = wifi_strings,
};

static void wifi_control(USBDevice *dev, USBPacket *p, int req, int value,
                         int index, int length, uint8_t *data)
{
    SX7WifiDevice *device = SX7_WIFI(dev);
    SX7Wifi *w = &device->radio;
    SX7BluetoothStatus *stats = &w->link->bluetooth;
    if (usb_desc_handle_control(dev, p, req, value, index, length, data) >= 0) {
        if (req == (DeviceOutRequest | USB_REQ_SET_CONFIGURATION)) {
            stats->configured = dev->configuration;
            if (!stats->configured) {
                sx7_hci_reset(&device->port, w->link);
                sx7_bt_reset(&device->bt, stats);
            }
        } else if (req == (InterfaceOutRequest | USB_REQ_SET_INTERFACE) && index == 1 && value) {
            stats->history |= BT_VOICE_INTERFACE;
        }
        return;
    }
    if (sx7_bt_usb_request(req, value, index)) {
        bool was_scanning = device->bt.scanning;
        if (!stats->configured) {
            stats->errors++;
            p->status = USB_RET_STALL;
        } else if (sx7_hci_command(&device->port, &device->bt, w->link, data, length)) {
            if (!was_scanning && device->bt.scanning) {
                /* QEMU's virtual clock already includes the board time scale. */
                device->bt.scan_start_us = qemu_clock_get_us(QEMU_CLOCK_VIRTUAL);
            }
            usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, BT_INTERRUPT), 0);
        } else {
            p->status = USB_RET_STALL;
        }
        return;
    }
    w->link->phy_reads++;
    if (!index && (req == 0xc105 || req == 0xc108) && length >= 4) {
        /* Download protocol GETVER / RESETCFG. Firmware is already resident. */
        p->actual_length = MIN(length, 24);
        memset(data, 0, p->actual_length);
        stl_le_p(data, 0xa123);
    } else if (index == WLAN_INTERFACE && req == 0x2100 && length >= 16) {
        sx7_wifi_command(w, data, length);
    } else if (index == WLAN_INTERFACE && req == 0xa101 && w->reply_size) {
        p->actual_length = MIN((unsigned)length, w->reply_size);
        memcpy(data, w->reply, p->actual_length);
        w->reply_size = 0;
    } else {
        w->link->invalid++;
        p->status = USB_RET_STALL;
    }
}

static void wifi_data(USBDevice *dev, USBPacket *p)
{
    SX7WifiDevice *device = SX7_WIFI(dev);
    SX7Wifi *w = &device->radio;
    uint8_t data[SX7_MTU + 4];
    if (p->ep->nr == 2) {
        w->link->bluetooth.history |= BT_ACL_TRAFFIC;
        if (w->link->hci.enabled) {
            if (p->pid == USB_TOKEN_IN) {
                unsigned n = sx7_hci_read(&device->port, &device->bt, w->link, true, data, p->iov.size);
                if (n) {
                    usb_packet_copy(p, data, n);
                } else {
                    p->status = USB_RET_NAK;
                }
            } else if (p->pid != USB_TOKEN_OUT || p->iov.size > BT_ACL_BYTES + 4) {
                p->status = USB_RET_STALL;
            } else if (!sx7_hci_space(&w->link->hci.outgoing)) {
                p->status = USB_RET_NAK;
            } else {
                usb_packet_copy(p, data, p->iov.size);
                int result = sx7_hci_acl_out(&device->port, w->link, data, p->iov.size);
                if (result == SX7_ACL_BUSY) {
                    p->actual_length = 0;
                    p->status = USB_RET_NAK;
                } else if (result == SX7_ACL_ERROR) {
                    p->status = USB_RET_STALL;
                }
            }
            return;
        }
        SX7Peer *peer = &device->bt.peer;
        if (p->pid == USB_TOKEN_IN && peer->acl_size) {
            unsigned n = sx7_peer_in(peer, data, p->iov.size);
            usb_packet_copy(p, data, n);
            return;
        }
        if (p->pid == USB_TOKEN_OUT && peer->linked && p->iov.size <= BT_LE_BYTES + 4) {
            if (peer->credit >= BT_LE_COUNT || peer->acl_size) {
                p->status = USB_RET_NAK;
                return;
            }
            usb_packet_copy(p, data, p->iov.size);
            sx7_peer_out(peer, &w->link->bluetooth, data, p->iov.size);
            usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, BT_INTERRUPT), 0);
            if (peer->acl_size) {
                usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, 2), 0);
            }
            return;
        }
    }
    if (p->pid == USB_TOKEN_IN) {
        if (p->ep->nr == BT_INTERRUPT) {
            w->link->bluetooth.history |= BT_EVENT_POLL;
            unsigned n = sx7_hci_read(&device->port, &device->bt, w->link, false, data, p->iov.size);
            if (n) {
                usb_packet_copy(p, data, n);
                return;
            }
        }
        if (p->ep->nr == WLAN_BULK) {
            SX7Packet pkt;
            bool pending = w->count;
            if (pending) {
                pkt = w->events[w->head];
                w->head = (w->head + 1) % SX7_WIFI_EVENTS;
                w->count--;
            }
            if (pending || sx7_wifi_receive(w, &pkt)) {
                if (pkt.size + 4u > p->iov.size) {
                    w->link->missed++;
                    p->status = USB_RET_BABBLE;
                    return;
                }
                stl_le_p(data, 0x20);
                memcpy(data + 4, pkt.bytes, pkt.size);
                usb_packet_copy(p, data, pkt.size + 4);
                if (pending) {
                    w->link->events++;
                } else {
                    w->link->rx++;
                }
                return;
            }
        }
        p->status = USB_RET_NAK;
    } else if (p->pid == USB_TOKEN_OUT && p->ep->nr == WLAN_BULK &&
               p->iov.size <= sizeof(data) && p->iov.size >= 18) {
        usb_packet_copy(p, data, p->iov.size);
        unsigned offset = 4u + 4u * data[3];
        if ((data[0] & 8) && offset < p->iov.size) {
            sx7_lan_checksums(data + offset, p->iov.size - offset, 3);
        }
        if (w->associated && sx7_connected(w->link) && (data[0] >> 4) == 2 && offset <= p->iov.size &&
            sx7_enqueue(&w->link->to_host, data + offset, p->iov.size - offset)) {
            w->link->tx++;
        } else {
            w->link->missed++;
        }
    } else {
        p->status = USB_RET_STALL;
    }
}

static void wifi_tick(void *opaque)
{
    USBDevice *dev = opaque;
    SX7WifiDevice *device = SX7_WIFI(dev);
    SX7Wifi *w = &device->radio;
    sx7_wifi_tick(w);
    if (dev->attached && w->link->hci.enabled) {
        if (device->port.event.size || sx7_hci_pending(&w->link->hci.events)) {
            usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, BT_INTERRUPT), 0);
        }
        if (device->port.acl.size || sx7_hci_pending(&w->link->hci.acl)) {
            usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, 2), 0);
        }
    } else if (dev->attached && sx7_bt_beacon(&device->bt, &w->link->bluetooth,
                                       qemu_clock_get_us(QEMU_CLOCK_VIRTUAL))) {
        usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, BT_INTERRUPT), 0);
    }
    SX7Frames *incoming = &w->link->to_device;
    if (dev->attached && (w->count || (w->associated &&
        qatomic_load_acquire(&incoming->head) != qatomic_read(&incoming->tail)))) {
        usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, WLAN_BULK), 0);
    }
    timer_mod(device->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 2);
}

static void wifi_reset(USBDevice *dev)
{
    SX7WifiDevice *device = SX7_WIFI(dev);
    sx7_hci_reset(&device->port, device->radio.link);
    sx7_radio_reset(&device->radio, &device->bt);
}

static void wifi_realize(USBDevice *dev, Error **errp)
{
    SX7WifiDevice *device = SX7_WIFI(dev);
    device->radio.link = sx7_backend("/objects/sx7wifi", MiB);
    usb_desc_init(dev);
    device->timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, wifi_tick, dev);
    timer_mod(device->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 2);
}

static void wifi_unrealize(USBDevice *dev)
{
    timer_free(SX7_WIFI(dev)->timer);
}

static void wifi_class_init(ObjectClass *klass, const void *data)
{
    USBDeviceClass *uc = USB_DEVICE_CLASS(klass);
    radio_descriptors(&high_speed, true);
    radio_descriptors(&full_speed, false);
    uc->realize = wifi_realize;
    uc->unrealize = wifi_unrealize;
    uc->product_desc = "SX7A virtual Bluetooth and Wi-Fi";
    uc->usb_desc = &wifi_desc;
    uc->handle_attach = usb_desc_attach;
    uc->handle_reset = wifi_reset;
    uc->handle_control = wifi_control;
    uc->handle_data = wifi_data;
    set_bit(DEVICE_CATEGORY_NETWORK, DEVICE_CLASS(klass)->categories);
}

static const TypeInfo wifi_type = {
    .name = TYPE_SX7_WIFI,
    .parent = TYPE_USB_DEVICE,
    .instance_size = sizeof(SX7WifiDevice),
    .class_init = wifi_class_init,
};

static void wifi_register(void)
{
    type_register_static(&wifi_type);
}

type_init(wifi_register)
