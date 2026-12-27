/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7A Ethernet. The group 215 driver uses the MAC at f5030000,
 * enhanced 32-byte ring descriptors, the LAN8710 PHY at 0 and IRQ 61.
 * No virtual link is present on the regular diagnostic or recovery board. */
#ifndef SX7_GMAC_H
#define SX7_GMAC_H

#include "lumo-net.h"
#include "lumo-pman.h"

#define LAN_BASE 0xf5030000u
enum {
    MAC_CONFIG = 0, MII_COMMAND = 0x10, MII_DATA = 0x14, MAC_VERSION = 0x20,
    DMA_BUS = 0x1000, DMA_TX_KICK = 0x1004, DMA_RX_KICK = 0x1008,
    DMA_RX_BASE = 0x100c, DMA_TX_BASE = 0x1010, DMA_STATUS = 0x1014,
    DMA_CONTROL = 0x1018, DMA_MASK = 0x101c, DMA_TX_DESC = 0x1048,
    DMA_RX_DESC = 0x104c, DMA_TX_BUF = 0x1050, DMA_RX_BUF = 0x1054
};

typedef struct {
    SX7Net *link;
    uint16_t phy[32];
    uint8_t *ram;
    uint32_t reg[2048];
    qemu_irq irq;
    QEMUTimer *timer;
    bool raised;
} SX7GMAC;

#define LAN_REG(s, offset) ((s)->reg[(offset) / 4])

/* Address translation for this profile's three DRAM windows only.
 * A descriptor must never turn an I/O address into a host pointer. The
 * memory guard (lumo-pman.h) decides about the rest. */
static uint8_t *sx7_lan_ram(SX7GMAC *s, uint32_t address, uint32_t size, uint32_t kind)
{
    if (!address || !size || size > SX7_MTU + 4 || !pman_pass(PMAN_ETHERNET, kind, address, size)) {
        return NULL;
    }
    if (address <= 0x60000000 - size) {
        return s->ram + address;
    }
    if (address >= 0x80000000 && address <= 0xc0000000 - size) {
        return s->ram + (address - 0x20000000);
    }
    return NULL;
}

static void sx7_lan_irq(SX7GMAC *s)
{
    uint32_t enabled = LAN_REG(s, DMA_STATUS) & LAN_REG(s, DMA_MASK);
    /* Require the normal summary enable and at least one enabled
     * completion source. Masking the line leaves the status latched. */
    bool level = (enabled & (1u << 16)) && (enabled & (1u | (1u << 6)));
    if (level != s->raised) {
        s->raised = level;
        s->link->irq_count += level;
        qemu_set_irq(s->irq, level);
    }
}

static uint32_t *sx7_lan_desc(SX7GMAC *s, unsigned current)
{
    uint32_t address = LAN_REG(s, current);
    if (!address || address % 4) {
        return NULL;
    }
    return (uint32_t *)sx7_lan_ram(s, address, 32, PMAN_READ | PMAN_WRITE);
}

static void sx7_lan_complete(SX7GMAC *s, uint32_t *desc, bool tx, uint32_t status)
{
    unsigned current = tx ? DMA_TX_DESC : DMA_RX_DESC;
    uint32_t ctrl = le32_to_cpu(desc[tx ? 0 : 1]);
    uint32_t next = LAN_REG(s, current) + 32;
    if (ctrl & (1u << (tx ? 20 : 14))) {
        next = le32_to_cpu(desc[3]);
    } else if (ctrl & (1u << (tx ? 21 : 15))) {
        next = LAN_REG(s, tx ? DMA_TX_BASE : DMA_RX_BASE);
    }
    LAN_REG(s, current) = next;
    qatomic_store_release(desc, cpu_to_le32(status & 0x7fffffffu));
    if (tx ? (ctrl & (1u << 30)) != 0 : !(ctrl & (1u << 31))) {
        LAN_REG(s, DMA_STATUS) |= (1u << 16) | (tx ? 1 : 64);
    }
}

static void sx7_lan_pump(SX7GMAC *s)
{
    if (!sx7_connected(s->link)) {
        sx7_drain(&s->link->to_device);
        return;
    }
    uint32_t ctl = LAN_REG(s, DMA_CONTROL);
    uint32_t mac = LAN_REG(s, MAC_CONFIG);
    if ((ctl & 0x2000) && (mac & 8)) {
        for (unsigned n = 0; n < 32; n++) {
            uint32_t *desc = sx7_lan_desc(s, DMA_TX_DESC);
            uint32_t ctrl = desc ? le32_to_cpu(qatomic_load_acquire(desc)) : 0;
            if (!(ctrl & 0x80000000u)) {
                break;
            }
            uint32_t size = le32_to_cpu(desc[1]) & 0x1fff;
            uint32_t address = le32_to_cpu(desc[2]);
            uint8_t *data = sx7_lan_ram(s, address, size, PMAN_READ);
            LAN_REG(s, DMA_TX_BUF) = address;
            if (!data || size < 14 || size > SX7_MTU || (ctrl & 0x30000000) != 0x30000000) {
                s->link->invalid++;
                ctrl |= 0x8000;
            } else {
                uint8_t frame[SX7_MTU];
                memcpy(frame, data, size);
                sx7_lan_checksums(frame, size, (ctrl >> 22) & 3);
                if (sx7_enqueue(&s->link->to_host, frame, size)) {
                    s->link->tx++;
                } else {
                    s->link->missed++;
                }
            }
            sx7_lan_complete(s, desc, true, ctrl);
        }
    }
    if ((ctl & 2) && (mac & 4)) {
        SX7Packet frame;
        for (unsigned n = 0; n < 32; n++) {
            uint32_t *desc = sx7_lan_desc(s, DMA_RX_DESC);
            if (!desc || !(le32_to_cpu(qatomic_load_acquire(desc)) & 0x80000000u)
                    || !sx7_dequeue(&s->link->to_device, &frame)) {
                break;
            }
            uint32_t address = le32_to_cpu(desc[2]);
            uint32_t size = frame.size + 4; /* The driver subtracts the FCS. */
            uint8_t *data = sx7_lan_ram(s, address, size, PMAN_WRITE);
            if (!data || size > (le32_to_cpu(desc[1]) & 0x1fff)) {
                s->link->invalid++;
                break;
            }
            LAN_REG(s, DMA_RX_BUF) = address;
            memcpy(data, frame.bytes, frame.size);
            memset(data + frame.size, 0, 4);
            s->link->rx++;
            sx7_lan_complete(s, desc, false, (size << 16) | 0x320);
        }
    }
    sx7_lan_irq(s);
}

static void sx7_lan_tick(void *opaque)
{
    SX7GMAC *s = opaque;
    sx7_lan_pump(s);
    timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 1);
}

static void sx7_lan_init(SX7GMAC *s, uint8_t *ram, qemu_irq *irq)
{
    if (!object_resolve_path("/objects/sx7lan", NULL)) {
        return;
    }
    s->link = sx7_backend("/objects/sx7lan", MiB);
    s->ram = ram;
    s->irq = irq[61 - 32];
    s->phy[0] = 0x3100;
    s->phy[1] = 0x782d;
    s->phy[2] = 0x0007;
    s->phy[3] = 0xc0f1;
    s->phy[4] = 0x05e1;
    s->phy[5] = 0xc5e1;
    s->phy[6] = 1;
    s->phy[17] = 0x2000;
    s->phy[18] = 0xe0;
    s->phy[31] = 0x1018;
    LAN_REG(s, MAC_VERSION) = 0x1035;
    s->timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, sx7_lan_tick, s);
    timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 1);
}

static uint32_t sx7_lan_access(SX7GMAC *s, uint32_t reg, uint32_t v, bool write)
{
    unsigned off = reg - LAN_BASE;
    if (!write) {
        return LAN_REG(s, off);
    }
    switch (off) {
    case MII_COMMAND:
        if (v & 1) {
            unsigned id = (v >> 6) & 31;
            if (v & 2) {
                if (!(v & 0xf800)) {
                    s->phy[id] = LAN_REG(s, MII_DATA) & (id ? 0xffff : 0x7dff);
                }
            } else {
                s->link->phy_reads++;
                uint16_t data = s->phy[id];
                if (!sx7_connected(s->link)) {
                    if (id == 1) {
                        data &= ~0x24; /* Carrier and negotiation complete */
                    } else if (id == 5 || id == 6 || id == 31) {
                        data = 0;
                    }
                }
                LAN_REG(s, MII_DATA) = (v & 0xf800) ? 0xffff : data;
            }
        }
        v &= ~1u;
        break;
    case DMA_BUS:
        if (v & 1) {
            memset(&LAN_REG(s, DMA_BUS), 0, 0x60);
            sx7_lan_irq(s);
            s->link->resets++;
        }
        v &= ~1u;
        break;
    case DMA_RX_BASE:
        LAN_REG(s, DMA_RX_DESC) = v;
        break;
    case DMA_TX_BASE:
        LAN_REG(s, DMA_TX_DESC) = v;
        break;
    case DMA_STATUS:
        v = LAN_REG(s, DMA_STATUS) & ~v;
        break;
    case DMA_TX_KICK:
    case DMA_RX_KICK:
        sx7_lan_pump(s);
        return 0;
    }
    LAN_REG(s, off) = v;
    if (off == DMA_MASK || off == DMA_STATUS) {
        sx7_lan_irq(s);
    }
    return v;
}
#endif
