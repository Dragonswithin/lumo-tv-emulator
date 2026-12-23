/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Pin interrupts of the SX7's general-purpose inputs, on ARM interrupt 64.
 *
 * Twelve groups of eight pins each have a 16-bit word with one enable bit
 * per pin and, eight bits higher, the edge to watch. Six status words cover
 * 16 pins each. An edge on an enabled pin sets its status bit and a host
 * clears the bit by writing one to it. This model holds the interrupt line
 * high while any status bit is set. The stock driver, gpio_int_dev, asks
 * the interrupt controller for the line's rising edge.
 *
 * gpio_pulse() is a short pulse on one input, driven by another device
 * model of the ARM process. A pulse has both edges, so it reaches the host
 * with either edge setting. Which edge a zero selects is not known.
 * Direction, output and level words stay plain register storage.
 *
 * The including file supplies the SX7 type. All calls run under QEMU's big
 * lock. The status bits live in the board's register file, so a restart of
 * the main processors clears them. */
#ifndef LUMO_GPIO_H
#define LUMO_GPIO_H

#define GPIO_BASE 0xfb005500u
#define GPIO_BYTES 0x100u
#define GPIO_IRQ 64
#define GPIO_PINS 96u

static const uint8_t gpio_enables[GPIO_PINS / 8] = {
    0x16, 0x36, 0x56, 0x76, 0x96, 0xb6, 0xd6, 0xf6, 0x2a, 0x32, 0x4a, 0x52,
};
static const uint8_t gpio_statuses[GPIO_PINS / 16] = {0x18, 0x58, 0x98, 0xd8, 0x2c, 0x4c};

static void gpio_line(SX7 *s)
{
    uint32_t pending = 0;

    for (unsigned i = 0; i < GPIO_PINS / 16; ++i) {
        pending |= sx7_get(s->registers, GPIO_BASE + gpio_statuses[i], 2);
    }
    qemu_set_irq(s->irq[GPIO_IRQ - 32], pending != 0);
}

static void gpio_pulse(SX7 *s, unsigned pin)
{
    if (sx7_get(s->registers, GPIO_BASE + gpio_enables[pin / 8], 2) & (1u << (pin % 8))) {
        uint32_t status = GPIO_BASE + gpio_statuses[pin / 16];
        sx7_put(s->registers, status, 2, sx7_get(s->registers, status, 2) | (1u << (pin % 16)));
        gpio_line(s);
    }
}

/* Returns what the register holds after a write of SIZE bytes. */
static uint32_t gpio_write(SX7 *s, uint32_t reg, unsigned size, uint32_t value)
{
    uint32_t status = 0;

    if (reg - GPIO_BASE >= GPIO_BYTES) {
        return value;
    }
    for (unsigned i = 0; i < size; ++i) {
        for (unsigned j = 0; j < GPIO_PINS / 16; ++j) {
            if (((reg - GPIO_BASE + i) & ~1u) == gpio_statuses[j]) {
                status |= 0xffu << (8 * i);
            }
        }
    }
    if (status) {
        value = (value & ~status) | (sx7_get(s->registers, reg, size) & ~value & status);
        sx7_put(s->registers, reg, size, value);
        gpio_line(s);
    }
    return value;
}

#endif
