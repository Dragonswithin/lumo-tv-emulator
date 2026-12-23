/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The M60-D1's second SD host (0xfb00c000, ARM interrupt 59). Nothing
 * answers on it, although its state register reports a card.
 *
 * A TV's kernel counts 52 interrupts of this host at every boot and none
 * later. Linux probes a slot with 13 commands at each clock rate, and only
 * if the host reports a card. So a card is reported there, all commands end
 * in a timeout, and four rates are tried. An empty slot of QEMU's host
 * reports no card and gets no command at all.
 *
 * Four rates need a host that can go below 200 kHz. With QEMU's 52 MHz base
 * clock that takes the longer divider of SD host specification 3. The stock
 * driver's settings for DDR50 and HS200 belong to that version too. The
 * eMMC's host in lumo-sx7.c keeps version 2: from version 3 on Linux leaves
 * the block count command to the host, and QEMU's does not send it.
 *
 * The card here has no drive, which makes its base type leave every command
 * without a response. What is wired to the host on the board, if anything,
 * is not known. */
#ifndef LUMO_SLOT_H
#define LUMO_SLOT_H

#define SX7_SILENT_CARD "lumo-sx7a-silent-card"

static bool sx7_silent_inserted(SDState *card)
{
    return true;
}

static void sx7_silent_class_init(ObjectClass *klass, const void *data)
{
    OBJECT_CLASS_CHECK(SDCardClass, klass, TYPE_SD_CARD)->get_inserted = sx7_silent_inserted;
}

static const TypeInfo sx7_slot_types[] = {
    {
        .name = SX7_SILENT_CARD,
        .parent = TYPE_SD_CARD,
        .class_init = sx7_silent_class_init,
    },
};
DEFINE_TYPES(sx7_slot_types)

static void sx7_silent_slot(hwaddr base, qemu_irq irq)
{
    DeviceState *host = qdev_new(TYPE_SYSBUS_SDHCI);

    qdev_prop_set_uint8(host, "sd-spec-version", 3);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(host), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(host), 0, base);
    sysbus_connect_irq(SYS_BUS_DEVICE(host), 0, irq);
    qdev_realize_and_unref(qdev_new(SX7_SILENT_CARD), qdev_get_child_bus(host, "sd-bus"),
                           &error_fatal);
}

#endif
