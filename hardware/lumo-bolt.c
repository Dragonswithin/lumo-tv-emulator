/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Full-speed virtual receiver for the M60 guest. Synthetic HID state only.
 * No host keyboard, mouse, USB passthrough, pairing or receiver firmware. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/module.h"
#include "hw/usb/usb.h"
#include "desc.h"
#include "hw/misc/lumo-bus.h"
#include "hw/misc/lumo-bolt-reports.h"

#define TYPE_LUMO_BOLT "lumo-bolt"
OBJECT_DECLARE_SIMPLE_TYPE(LumoBolt, LUMO_BOLT)

enum { BOLT_INTERFACES = 4, BOLT_INPUTS = 3, BOLT_SLOTS = 256, BOLT_PAGE = 0xd2000, BOLT_MAGIC = 0x424f4c54 };
typedef struct {
    uint8_t interface, size, data[14];
} BoltReport;

typedef struct {
    uint32_t magic, configured, multiplier, leds, resets, reserved;
    uint32_t head[BOLT_INPUTS], tail[BOLT_INPUTS];
    BoltReport queue[BOLT_INPUTS][BOLT_SLOTS];
} BoltPort;
_Static_assert(sizeof(BoltPort) == 48 + 3 * 16 * 256, "sim/bolt.py layout");

struct LumoBolt {
    USBDevice parent_obj;
    BoltPort *port;
    QEMUTimer *timer;
    uint8_t protocol[BOLT_INTERFACES], idle[BOLT_INTERFACES], last[BOLT_INTERFACES][8];
    uint8_t feature;
    int64_t due[BOLT_INTERFACES];
};

static const USBDescStrings strings = {
    [1] = "Lumo lab", [2] = "Virtual Logi Bolt Receiver",
};

static const struct { const uint8_t *map; uint16_t bytes; uint8_t input; } reports[] = {
    {bolt_keyboard, sizeof(bolt_keyboard), 8}, {bolt_mouse, sizeof(bolt_mouse), 7},
    {bolt_consumer, sizeof(bolt_consumer), 2}, {bolt_aux, sizeof(bolt_aux), 0},
};
static USBDescIface interfaces[BOLT_INTERFACES];
static USBDescEndpoint endpoints[BOLT_INTERFACES];
static USBDescOther descriptors[BOLT_INTERFACES];
static uint8_t hid[BOLT_INTERFACES][9];

static const USBDescConfig config = {
    .bConfigurationValue = 1, .bNumInterfaces = BOLT_INTERFACES, .bmAttributes = USB_CFG_ATT_ONE,
    .bMaxPower = 49, .nif = BOLT_INTERFACES, .ifs = interfaces,
};
static const USBDescDevice full = {
    .bcdUSB = 0x0200, .bMaxPacketSize0 = 64, .bNumConfigurations = 1, .confs = &config,
};
static const USBDesc description = {
    .id = {.idVendor = 0x046d, .idProduct = 0xc548, .bcdDevice = 1,
           .iManufacturer = 1, .iProduct = 2},
    .full = &full, .str = strings,
};

static void bolt_reset(USBDevice *dev)
{
    LumoBolt *s = LUMO_BOLT(dev);
    BoltPort *p = s->port;
    qatomic_set(&p->configured, 0);
    for (unsigned i = 0; i < BOLT_INPUTS; ++i) {
        qatomic_store_release(&p->tail[i], qatomic_load_acquire(&p->head[i]));
    }
    p->leds = p->multiplier = s->feature = 0;
    ++p->resets;
    memset(s->last, 0, sizeof(s->last));
    memset(s->protocol, 1, sizeof(s->protocol));
    memset(s->idle, 0, sizeof(s->idle));
}

static unsigned bolt_input(LumoBolt *s, unsigned i, uint8_t *data)
{
    if (i == 1 && !s->protocol[i]) {
        data[0] = s->last[i][0] & 7;
        for (unsigned axis = 0; axis < 2; ++axis) {
            int delta = (int16_t)lduw_le_p(s->last[i] + 1 + 2 * axis);
            data[axis + 1] = CLAMP(delta, -127, 127);
        }
        return 3;
    }
    memcpy(data, s->last[i], reports[i].input);
    return reports[i].input;
}

static void bolt_control(USBDevice *dev, USBPacket *p, int req, int value, int index,
                         int length, uint8_t *data)
{
    LumoBolt *s = LUMO_BOLT(dev);
    if (usb_desc_handle_control(dev, p, req, value, index, length, data) >= 0) {
        if (req == (DeviceOutRequest | USB_REQ_SET_CONFIGURATION)) {
            if (!dev->configuration) {
                bolt_reset(dev);
            }
            qatomic_store_release(&s->port->configured, dev->configuration);
        }
        return;
    }
    if ((unsigned)index >= BOLT_INTERFACES) {
        p->status = USB_RET_STALL;
        return;
    }
    unsigned i = index, n = 0;
    uint8_t buf[8];
    const uint8_t *reply = buf;
    switch (req) {
    case InterfaceRequest | USB_REQ_GET_DESCRIPTOR:
        if (value == 0x2200) {
            reply = reports[i].map;
            n = reports[i].bytes;
        } else if (value == 0x2100) {
            reply = hid[i];
            n = sizeof(hid[i]);
        }
        break;
    case 0xa101: /* GET_REPORT */
        if (value == 0x100) {
            n = bolt_input(s, i, buf);
        } else if (value == 0x200 && !i) {
            buf[n++] = s->port->leds;
        } else if (value == 0x300 && (i == 1 || i == 3)) {
            buf[n++] = i == 1 ? s->port->multiplier : s->feature;
        }
        break;
    case 0x2109: /* SET_REPORT */
        if (length != 1) {
            break;
        }
        if (value == 0x200 && !i) {
            qatomic_set(&s->port->leds, data[0] & 31);
            return;
        }
        if (value == 0x300 && i == 1 && data[0] <= 1) {
            qatomic_set(&s->port->multiplier, data[0]);
            return;
        }
        if (value == 0x300 && i == 3) {
            s->feature = data[0];
            return;
        }
        break;
    case 0xa102: /* GET_IDLE */
        buf[n++] = s->idle[i];
        break;
    case 0x210a: /* SET_IDLE */
        s->idle[i] = value >> 8;
        s->due[i] = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 4 * s->idle[i];
        return;
    case 0xa103: /* GET_PROTOCOL */
        if (i < 2) {
            buf[n++] = s->protocol[i];
        }
        break;
    case 0x210b: /* SET_PROTOCOL */
        if (i < 2 && value <= 1) {
            s->protocol[i] = value;
            return;
        }
        break;
    }
    if (!n) {
        p->status = USB_RET_STALL;
        return;
    }
    p->actual_length = MIN(n, length);
    memcpy(data, reply, p->actual_length);
}

/* An unopened consumer endpoint must never stall keys or pointer events. */
static BoltReport *bolt_front(BoltPort *p, unsigned i)
{
    if (p->tail[i] == qatomic_load_acquire(&p->head[i])) {
        return NULL;
    }
    return &p->queue[i][p->tail[i] % BOLT_SLOTS];
}

static void bolt_data(USBDevice *dev, USBPacket *p)
{
    LumoBolt *s = LUMO_BOLT(dev);
    unsigned i = p->ep->nr - 1;
    if (p->pid != USB_TOKEN_IN || i >= BOLT_INPUTS) {
        p->status = USB_RET_STALL;
        return;
    }
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    BoltReport *r = bolt_front(s->port, i);
    if (r && r->interface == i && r->size == reports[i].input && r->size) {
        memcpy(s->last[i], r->data, reports[i].input);
        qatomic_store_release(&s->port->tail[i], s->port->tail[i] + 1);
    } else if (!reports[i].input || !s->idle[i] || now < s->due[i]) {
        p->status = USB_RET_NAK;
        return;
    }
    uint8_t data[8];
    unsigned n = bolt_input(s, i, data);
    usb_packet_copy(p, data, MIN(n, p->iov.size));
    if (i == 1) {
        memset(s->last[i] + 1, 0, 6); /* relative movement is consumed once */
    }
    s->due[i] = now + 4 * s->idle[i];
}

static void bolt_tick(void *opaque)
{
    USBDevice *dev = opaque;
    LumoBolt *s = LUMO_BOLT(dev);
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    if (dev->attached && s->port->configured) {
        for (unsigned i = 0; i < BOLT_INPUTS; ++i) {
            if (bolt_front(s->port, i) || (s->idle[i] && now >= s->due[i])) {
                usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, 1 + i), 0);
            }
        }
    }
    timer_mod(s->timer, now + 1);
}

static void bolt_realize(USBDevice *dev, Error **errp)
{
    LumoBolt *s = LUMO_BOLT(dev);
    uint8_t *video = sx7_backend("/objects/sx7video", MiB);
    s->port = (BoltPort *)(video + BOLT_PAGE);
    memset(s->port, 0, sizeof(*s->port));
    usb_desc_init(dev);
    bolt_reset(dev);
    qatomic_store_release(&s->port->magic, BOLT_MAGIC);
    s->timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, bolt_tick, dev);
    timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 1);
}

static void bolt_unrealize(USBDevice *dev)
{
    LumoBolt *s = LUMO_BOLT(dev);
    timer_free(s->timer);
    memset(s->port, 0, sizeof(*s->port));
}

static void bolt_class_init(ObjectClass *klass, const void *data)
{
    USBDeviceClass *uc = USB_DEVICE_CLASS(klass);
    for (unsigned i = 0; i < BOLT_INTERFACES; ++i) {
        memcpy(hid[i], (uint8_t[]){9, 0x21, 0x11, 1, 0, 1, 0x22, reports[i].bytes, reports[i].bytes >> 8}, 9);
        descriptors[i] = (USBDescOther){.length = 9, .data = hid[i]};
        endpoints[i] = (USBDescEndpoint){
            .bEndpointAddress = USB_DIR_IN | (i + 1), .bmAttributes = USB_ENDPOINT_XFER_INT,
            .wMaxPacketSize = 8, .bInterval = 2,
        };
        interfaces[i] = (USBDescIface){
            .bInterfaceNumber = i, .bInterfaceClass = 3, .bInterfaceSubClass = i < 2,
            .bInterfaceProtocol = i < 2 ? 1 + i : 0, .ndesc = 1, .descs = descriptors + i,
            .bNumEndpoints = 1, .eps = endpoints + i,
        };
    }
    uc->realize = bolt_realize;
    uc->unrealize = bolt_unrealize;
    uc->product_desc = "Virtual Logi Bolt Receiver";
    uc->usb_desc = &description;
    uc->handle_attach = usb_desc_attach;
    uc->handle_reset = bolt_reset;
    uc->handle_control = bolt_control;
    uc->handle_data = bolt_data;
    set_bit(DEVICE_CATEGORY_INPUT, DEVICE_CLASS(klass)->categories);
}

static const TypeInfo bolt_type = {
    .name = TYPE_LUMO_BOLT,
    .parent = TYPE_USB_DEVICE,
    .instance_size = sizeof(LumoBolt),
    .class_init = bolt_class_init,
};

static void bolt_register(void)
{
    type_register_static(&bolt_type);
}
type_init(bolt_register)
