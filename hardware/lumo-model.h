/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SoC model word for the SX7B comparison board (LUMO_SX7B_BOARD builds).
 * lumo-bus.h answers it for both the ARM and media CPUs, so neither CPU can
 * overwrite it. Both stock SX7B graphics drivers recognize 0x9710 as
 * HiDTVPRO_SX7B. The M60-D1 board reports the SX7 word 0x9700 from
 * lumo-sx7.c instead and never includes this header. */
#ifndef LUMO_SX7B_MODEL_H
#define LUMO_SX7B_MODEL_H

#include <stdbool.h>
#include <stdint.h>

/* Matches the ARM 0xf500e000 and media 0x1500e000 views of the word. */
static inline bool sx7b_model_register(uint32_t reg)
{
    return (reg & 0x0ffffffcu) == 0x0500e000u;
}

/* Little-endian, read-only; byte reads return the addressed byte. */
static inline uint32_t sx7b_model_read(uint32_t reg, unsigned size)
{
    uint32_t value = 0x9710u >> ((reg & 3u) * 8);
    return size == 1 ? (uint8_t)value : value;
}

#endif
