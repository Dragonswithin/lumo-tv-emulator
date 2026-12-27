/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The registers of the M60-D1's display processor as plain memory, for the
 * tests of hardware/lumo-panel.h: sx7a_capture.c checks the picture that comes
 * in, sx7a_panel.c the frames that go out and sx7a_follow.c the rate that the
 * two settle at. An access outside the modeled registers, or of an unexpected
 * size, ends the test.
 *
 * Each test uses only a part of the model, so functions may stay unused here.
 * A check that its own test never calls is still an error. */
#ifndef LUMO_TEST_SX7A_DISPLAY_H
#define LUMO_TEST_SX7A_DISPLAY_H

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
static uint32_t sx7_get(uint8_t *regs, uint32_t address, unsigned size);
static void sx7_put(uint8_t *regs, uint32_t address, unsigned size, uint32_t word);

#include "../hardware/lumo-source.h"
#include "../hardware/lumo-clock.h"
#include "../hardware/lumo-feed.h"

#define PANEL_STATUS  0x19a00358u
#define PANEL_CONTROL 0x19a00134u
#define PANEL_ENABLE 0x19a00130u
#define PANEL_TIMING 0x19a00808u
#define DETN_LINE (1ULL << 30)
#define PANEL_LINE (1ULL << 35)

#include "../hardware/lumo-banks.h"

typedef struct {
    uint8_t *registers, *video;
    SX7Scan panel, processor;
    SX7Banks banks[2];
    SX7Capture capture;
    SX7Feed feed;
} SX7Media;

static uint8_t cells[0x910000];
static _Alignas(8) uint8_t video[0x7000];
static uint32_t active;
static uint8_t pll[2];
static uint8_t scanout[MPD_STRIDE]; /* the decoder's channel 0 */

static uint32_t sx7_panel_flags(uint8_t *regs)
{
    assert(regs == cells);
    return active;
}

static uint32_t sx7_get(uint8_t *regs, uint32_t address, unsigned size)
{
    uint32_t word = 0;
    if (regs == video) {
        assert(size == 4 && address <= sizeof(video) - size);
        memcpy(&word, video + address, size);
        return word;
    }
    if (address == 0x1500e87b || address == 0x1500e892) {
        assert(size == 1);
        return pll[address == 0x1500e892];
    }
    if (address - MPD_PORT < sizeof(scanout)) {
        assert(size == 4);
        memcpy(&word, scanout + (address - MPD_PORT), size);
        return word;
    }
    assert(address >= 0x19300000 && address <= 0x19c0fffc && (size == 1 || size == 4));
    memcpy(&word, regs + (address - 0x19300000), size);
    return word;
}

static void sx7_put(uint8_t *regs, uint32_t address, unsigned size, uint32_t word)
{
    if (regs == video) {
        assert(size == 4 && address <= sizeof(video) - size);
        memcpy(video + address, &word, size);
        return;
    }
    assert(address >= 0x19300000 && address <= 0x19c0fffc && (size == 1 || size == 4));
    memcpy(regs + (address - 0x19300000), &word, size);
}

#include "../hardware/lumo-panel.h"

/* Program the decoder's channel 0. */
static void raster(unsigned reg, uint32_t value)
{
    memcpy(scanout + reg, &value, sizeof(value));
}

static void control(SX7Media *s, uint32_t reg, uint32_t value)
{
    sx7_put(s->registers, reg, 4, value);
    assert(panel_write(s, reg, value));
}

#pragma GCC diagnostic pop
#endif
