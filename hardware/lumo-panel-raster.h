/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The raster that the M60-D1's main chip sends to its panel converter, read
 * from the registers that the display firmware programs.
 *
 * lumo-panel.h times the panel's frames with sx7a_panel_line(). lumo-frcx.h
 * uses sx7a_panel_signal() to describe that picture to the guest while the
 * converter shows the main chip. Both only read the shared register page.
 * sx7_get comes from the including file. */
#ifndef LUMO_PANEL_RASTER_H
#define LUMO_PANEL_RASTER_H

#include <stdint.h>
#include "lumo-clock.h"

#define PANEL_TIMING 0x19a00808u /* as in lumo-bus.h */
#define PANEL_PLL_FAMILY 0x1500e87bu
#define PANEL_PLL_SELECT 0x1500e892u

/* The duration of one panel line in units of SX7Scan. The stock firmware
 * sends 4,400 pixels per line at 594 MHz for 2160p. For 1080p it sends
 * 2,208, at 297 MHz for 100 and 120 Hz and at 148.5 MHz below that. Zero
 * for anything else, such as a new raster before its clock is selected. */
static inline uint32_t sx7a_panel_line(uint8_t *registers)
{
    uint32_t pixels = (sx7_get(registers, PANEL_TIMING, 4) & 65535) + 1;
    unsigned selector = sx7_get(registers, PANEL_PLL_SELECT, 1) >> 3 & 3;
    if ((sx7_get(registers, PANEL_PLL_FAMILY, 1) & 127) != 98 ||
        pixels != (selector ? 2208 : 4400)) {
        return 0;
    }
    return pixels * sx7a_pixel_units(selector);
}

/* A picture on the lines to the converter. No width means no picture. */
typedef struct {
    uint16_t width, height;
    uint8_t rate; /* the nearest usual one in Hz, or 0 */
} SX7PanelSignal;

static inline SX7PanelSignal sx7a_panel_signal(uint8_t *registers)
{
    static const uint8_t rates[] = {24, 25, 30, 48, 50, 60, 100, 120};
    uint32_t line = sx7a_panel_line(registers), lines = (sx7_get(registers, PANEL_TIMING, 4) >> 16) + 1;
    unsigned scale = line == 4400 * sx7a_pixel_units(0) ? 2 : 1;
    SX7PanelSignal signal = {0};
    if (!line || lines < 1080 * scale) {
        return signal;
    }
    signal.width = 1920 * scale;
    signal.height = 1080 * scale;
    uint32_t rate = sx7a_scan_rate((uint64_t)line * lines);
    for (unsigned i = 0; i < sizeof(rates); i++) {
        uint32_t usual = rates[i] * 1000;
        if (rate > usual - usual / 50 && rate < usual + usual / 50) {
            signal.rate = rates[i];
        }
    }
    return signal;
}

/* The color format on those lines, counted as in frcx_encoding(): 3 for
 * 4:4:4, 1 for RGB, or 0 without a picture. The display firmware sets this
 * register from its mode tables. Its meaning is inferred from the stock
 * software: it names the matching format to the converter after each change,
 * and covers the picture until then. */
#define PANEL_COLOR 0x195603c4u

static inline unsigned sx7a_panel_color(uint8_t *registers)
{
    return !sx7a_panel_signal(registers).width ? 0 : sx7_get(registers, PANEL_COLOR, 4) & 1 ? 1 : 3;
}

#endif
