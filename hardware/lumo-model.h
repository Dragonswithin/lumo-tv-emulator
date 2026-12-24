/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The SoC's model word. lumo-bus.h answers it for the ARM and both media
 * processors, so none of them can overwrite it.
 *
 * Both stock graphics drivers recognize 0x9710 as HiDTVPRO_SX7B and 0x9700
 * as HiDTVPro SX7. The M60-D1's display firmware reads it too and calls
 * 0x9700 chip type 0xd00. It leaves out the audio return channel and part of
 * the color setup on a chip that it does not know. LUMO_SX7B_BOARD builds
 * are the SX7B comparison board. */
#ifndef LUMO_MODEL_H
#define LUMO_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef LUMO_SX7B_BOARD
#define SX7_MODEL 0x9710u
#else
#define SX7_MODEL 0x9700u
#endif

/* Matches the ARM 0xf500e000 and media 0x1500e000 views of the word. */
static inline bool sx7_model_register(uint32_t reg)
{
    return (reg & 0x0ffffffcu) == 0x0500e000u;
}

/* Little-endian, read-only; byte reads return the addressed byte. */
static inline uint32_t sx7_model_read(uint32_t reg, unsigned size)
{
    uint32_t value = SX7_MODEL >> ((reg & 3u) * 8);
    return size == 1 ? (uint8_t)value : value;
}

#endif
