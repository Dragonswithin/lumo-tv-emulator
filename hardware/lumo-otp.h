/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7A virtual OTP read ports and the loader's fuse word. No backing
 * file, physical device, programming operation or real identity exists.
 * Completion means that the virtual read has finished. The guest alone
 * decides what to do with the data. The fuse word at 0xf104110c is
 * provisioned at machine init from the operator's LUMO_OTP_FUSES
 * environment variable; see sx7_otp_fuse_word() below. */
#ifndef LUMO_OTP_H
#define LUMO_OTP_H

#include <stdint.h>
#include <stdlib.h>

#define SX7_OTP_ARM     0xf1041000u
#define SX7_OTP_DISPLAY 0x11051000u
#define SX7_OTP_COUNT   8192u
#define SX7_OTP_DETACH  (SX7_OTP_COUNT + 5 * 16)
#define SX7_OTP_COMMAND 0x20u
#define SX7_OTP_STATUS  0x24u
#define SX7_OTP_READ    0xc2u
#define SX7_OTP_DONE    0x10u
#define SX7_OTP_ERROR   0x20u

/* The stock loader's fuse word, served by the plain register store
 * (0xf104110c lies outside the 0x40-byte OTP command window above).
 * Measured in the emulator: bit 1 is the sole secure-boot enforcement
 * trigger — with it set the loader reads the word once, prints no
 * verdict and busy-spins with no further MMIO; with it clear the loader
 * reads the word at every stage transition, prints "Secure boot is
 * false" and boots. The OTP command window itself is never touched by
 * the loader, so this word is the entire fuse interface. */
#define SX7_OTP_FUSE_WORD 0xf104110cu

/* Operator knob: LUMO_OTP_FUSES (hex, e.g. 0x1e010003 for the physical
 * M60-D1's FC_2) provisions the fuse word at machine init. Default 0
 * keeps the unprovisioned board. */
static inline uint32_t sx7_otp_fuse_word(void)
{
    const char *value = getenv("LUMO_OTP_FUSES");
    return value ? (uint32_t)strtoul(value, NULL, 0) : 0;
}

/* Four ARM masters and one display master. Each owns four counters.
 * The separate host page never records an address or transferred data. */
static void sx7_otp_count(uint8_t *page, unsigned master, unsigned event)
{
    if (page && master < 5 && event < 4) {
        unsigned offset = SX7_OTP_COUNT + 16 * master + 4 * event;
        sx7_put(page, offset, 4, sx7_get(page, offset, 4) + 1u);
    }
}

static void sx7_otp_read(uint8_t *page, uint32_t offset, unsigned master, unsigned size)
{
    if (size == 4 && (offset == SX7_OTP_COMMAND || offset == SX7_OTP_STATUS)) {
        sx7_otp_count(page, master, offset == SX7_OTP_STATUS ? 0 : 1);
    }
}

/* Return false only for ordinary bus storage, including the original
 * unconnected-port behavior in the comparison runs. */
static bool sx7_otp_write(uint8_t *bus, uint8_t *page, uint32_t reg, uint32_t base,
                          unsigned master, unsigned size, uint32_t value)
{
    uint32_t off = reg - base;
    if (!page || (base != SX7_OTP_ARM && base != SX7_OTP_DISPLAY) ||
        off < SX7_OTP_COMMAND || off >= 0x3c) {
        return false;
    }
    bool read = size == 4 && off == SX7_OTP_COMMAND && (value >> 24) == SX7_OTP_READ;
    bool command = off == SX7_OTP_COMMAND && size == 4 && (value >> 24);
    if (command) {
        sx7_otp_count(page, master, read ? 2 : 3);
    }
    unsigned bit = base == SX7_OTP_ARM ? 1 : 2;
    if (sx7_get(page, SX7_OTP_DETACH, 4) & bit) {
        return false;
    }
    if (off != SX7_OTP_COMMAND || size != 4) {
        return true; /* Read-only status, flags and data. No partial commands. */
    }
    if (!command) {
        sx7_put(bus, reg, 4, value);
        return true;
    }
    /* Synchronous, zero-latency model. Clear the command byte last.
     * Only a word-sized read may report completion. */
    sx7_put(bus, base + SX7_OTP_STATUS, 4, 0);
    for (unsigned i = 0x28; i <= 0x38; i += 4) {
        sx7_put(bus, base + i, 4, 0);
    }
    sx7_put(bus, base + SX7_OTP_STATUS, 4, read ? SX7_OTP_DONE : SX7_OTP_ERROR);
    sx7_put(bus, reg, 4, value & 0xffffffu);
    return true;
}
#endif
