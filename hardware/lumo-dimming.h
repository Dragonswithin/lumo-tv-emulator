/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7B backlight SPI. Model the two observed DMA channels and their own
 * small, fixed buffers. These pins have no attached driver in this profile. */
#ifndef LUMO_DIMMING_H
#define LUMO_DIMMING_H
#define DIMMER_PORT 0x1503c000u
#define DIMMER_STRIDE 0x2000u
#define DIMMER_TX 0x1100u
#define DIMMER_RX 0x1120u
#define DIMMER_PAGE 0x0c068000u
#define DIMMER_LIMIT 512u
#define DIMMER_WIRE_HZ 166000000u

typedef struct {
    int64_t due;
    uint32_t len, divider;
    bool receive;
    uint8_t last_shift;
    uint32_t transfers, bytes, ignored;
} SX7Dimming;

/* Constrain both sides and the transfer mode. Guest-provided addresses
 * are never used as host pointers. Check the descriptors again at expiry. */
static bool dimmer_descriptor(uint8_t *bus, unsigned index, uint32_t count, bool rx)
{
    uint32_t port = DIMMER_PORT + index * DIMMER_STRIDE;
    uint32_t start = DIMMER_PAGE + index * 1024 + (rx ? DIMMER_LIMIT : 0);
    uint32_t desc = port + (rx ? DIMMER_RX : DIMMER_TX);
    return sx7_get(bus, desc, 4) == (rx ? 12 : start) &&
           sx7_get(bus, desc + 4, 4) == (rx ? start : 12) &&
           sx7_get(bus, desc + 8, 4) == 0 &&
           sx7_get(bus, desc + 12, 4) == ((rx ? 0x8902d000u : 0x86009000u) | count) &&
           sx7_get(bus, desc + 16, 4) == (rx ? 0x9001u : 0x8841u);
}

static bool dimmer_valid(const SX7Dimming *d, uint8_t *bus, unsigned i)
{
    uint32_t base = DIMMER_PORT + i * DIMMER_STRIDE;
    uint32_t ctrl = sx7_get(bus, base + 0x28, 4);
    return sx7_get(bus, base, 4) == 1 && sx7_get(bus, base + 4, 4) == 1 &&
           sx7_get(bus, base + 0x18, 4) == 0x97 &&
           sx7_get(bus, base + 0x24, 4) == d->divider << 8 &&
           (ctrl == 0x107 || ctrl == 0x20107) &&
           sx7_get(bus, base + 0x1030, 4) == 1 &&
           dimmer_descriptor(bus, i, d->len, false) &&
           (d->receive ? dimmer_descriptor(bus, i, d->len, true)
                       : !(sx7_get(bus, base + DIMMER_RX + 16, 4) & 1));
}

static void dimmer_write(SX7Dimming *unit, uint8_t *bus, uint32_t reg, unsigned size, uint32_t value, int64_t now)
{
    unsigned i = (reg - DIMMER_PORT) / DIMMER_STRIDE;
    if (i >= 2 || size != 4) {
        return;
    }
    uint32_t base = DIMMER_PORT + i * DIMMER_STRIDE;
    SX7Dimming *d = unit + i;
    if (reg == base && value != 1) {
        d->due = 0;
        sx7_put(bus, base + 0x1c, 4, 0);
        return;
    }
    if (reg != base + DIMMER_TX + 16 || value != 0x8841) {
        return;
    }
    if (d->due) {
        d->ignored++;
        return;
    }
    d->len = sx7_get(bus, base + DIMMER_TX + 12, 4) & 4095;
    d->divider = sx7_get(bus, base + 0x24, 4) >> 8;
    d->receive = (sx7_get(bus, base + DIMMER_RX + 16, 4) & 1) != 0;
    if (!d->len || d->len > DIMMER_LIMIT || !d->divider || d->divider > 65535 || !dimmer_valid(d, bus, i)) {
        d->ignored++;
        return;
    }
    int64_t cycles = (int64_t)d->len * 8 * d->divider;
    int64_t delay = (cycles * 1000000000 + DIMMER_WIRE_HZ - 1) / DIMMER_WIRE_HZ;
    if (now < 0 || now > INT64_MAX - delay) {
        d->ignored++;
        return;
    }
    d->due = now + delay;
    sx7_put(bus, base + 0x1c, 4, 0x10);
}

static void dimmer_tick(SX7Dimming *unit, uint8_t *bus, uint8_t *page, int64_t now)
{
    for (unsigned i = 0; i < 2; i++) {
        SX7Dimming *d = unit + i;
        if (!d->due || now < d->due) {
            continue;
        }
        d->due = 0;
        if (!dimmer_valid(d, bus, i)) {
            d->ignored++;
            sx7_put(bus, DIMMER_PORT + i * DIMMER_STRIDE + 0x1c, 4, 0);
            continue;
        }
        uint32_t base = DIMMER_PORT + i * DIMMER_STRIDE;
        for (unsigned k = 0; k < d->len; k++) {
            /* Disconnected MISO with an assumed pull-up, never a device ID. */
            d->last_shift = sx7_get(page, i * 1024 + k, 1);
            if (d->receive) {
                sx7_put(page, i * 1024 + DIMMER_LIMIT + k, 1, 0xff);
            }
        }
        if (d->receive) {
            sx7_put(bus, base + DIMMER_RX + 12, 4, 0x8902d000u);
            sx7_put(bus, base + DIMMER_RX + 16, 4, 0x9000);
        }
        sx7_put(bus, base + DIMMER_TX + 12, 4, 0x86009000u);
        sx7_put(bus, base + DIMMER_TX + 16, 4, 0x8840);
        sx7_put(bus, base + 0x1c, 4, 1);
        d->transfers++;
        d->bytes += d->len;
    }
}
/* The two flip words precede these aggregate counters in the host-only
 * video monitor. They are sampled independently, never by the guest. */
static void dimmer_report(const SX7Dimming *unit, uint8_t *video)
{
    sx7_put(video, 8, 4, unit[0].transfers + unit[1].transfers);
    sx7_put(video, 12, 4, unit[0].bytes + unit[1].bytes);
    sx7_put(video, 16, 4, unit[0].ignored + unit[1].ignored);
}
#endif
