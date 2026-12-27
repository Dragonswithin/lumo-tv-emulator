/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise both SX7 models with the same switch logic as the board, with simple in-memory
 * register cells and synthetic control words. No firmware is required. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static uint8_t regs[8192], report[0x500c];
typedef struct {
    uint8_t *registers, *video;
} SX7;

static uint8_t *cell(uint8_t *area, uint32_t at, unsigned size)
{
    assert(size == 4 && !(at & 3));
    if (area == regs) {
        /* Keep the separate OSD block and the shared overlay block in
         * different pages, so a model reading the wrong one sees zeros. */
        if (at - 0xf9540000u <= 4092) {
            return regs + 4096 + (at & 4095);
        }
        assert(at - 0xf9500000u <= 4092);
        return regs + (at & 4095);
    }
    assert(area == report && (at <= 4 || at == 0x5000 || at == 0x5004 || at == 0x5008));
    return report + at;
}

static uint32_t sx7_get(uint8_t *area, uint32_t at, unsigned size)
{
    uint32_t value;
    memcpy(&value, cell(area, at, size), 4);
    return value;
}

static void sx7_put(uint8_t *area, uint32_t at, unsigned size, uint32_t value)
{
    memcpy(cell(area, at, size), &value, 4);
}

static bool sx7_panel_flags(uint8_t *area)
{
    assert(area == regs);
    return false;
}

#include "../hardware/lumo-flip.h"

#define PLANE(offset) ((offset) ? SX7B_OVERLAY + (offset) : SX7_PRIMARY)

static void prepare(uint32_t offset, uint32_t base)
{
    uint32_t osd = PLANE(offset);
    sx7_put(regs, osd, 4, offset ? 0x03c006a0 : SX7_TARGET_X << 16);
    sx7_put(regs, osd + 4, 4, offset ? 0x021c0336 : SX7_TARGET_Y << 16);
    sx7_put(regs, osd + 8, 4, 0xc0000000 | base);
    sx7_put(regs, osd + 0x10, 4, offset ? 0x00780078 : 0x01e001e0);
    sx7_put(regs, osd + 0x20, 4, 0x800117);
    sx7_put(regs, osd + 0x30, 4, offset ? 0x01e0010e : 0x07800438);
    sx7_put(regs, osd + 0x58, 4, base);
}

#ifdef LUMO_SX7A_488
/* A 720p overlay has its own slot so a change in source size cannot
 * reinterpret a 1080p page while the new transfer is pending. */
static void scaled_overlay(bool padded)
{
    const uint32_t osd = SX7B_OVERLAY + 0x800;
    const uint32_t pitch = padded ? 0x014001e0 : 0x01400140;
    const uint32_t stride = padded ? 7680 : 5120;
    const uint32_t page = 0x3300000u - stride * 720 / 16;
    for (unsigned uhd = 0; uhd < 2; ++uhd) {
        memset(report, 0, sizeof(report));
        memset(regs, 0, sizeof(regs));
        prepare(0x800, page);
        uint32_t x = uhd ? 0x0f000100 : 0x07800100;
        uint32_t y = uhd ? 0x0870000c : 0x0438000c;
        sx7_put(regs, osd, 4, x);
        sx7_put(regs, osd + 4, 4, y);
        sx7_put(regs, osd + 0x10, 4, pitch);
        sx7_put(regs, osd + 0x14, 4, uhd ? 0x01550155 : 0x02ab02aa);
        sx7_put(regs, osd + 0x30, 4, 0x050002d0);
        sx7_put(regs, osd + 0x48, 4, pitch);
        sx7_put(regs, osd + 0x50, 4, x);
        sx7_put(regs, osd + 0x54, 4, y);
        const uint32_t fields[] = {0, 4, 8, 0x10, 0x14, 0x20, 0x30, 0x48, 0x50, 0x54, 0x58};
        for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
            uint32_t at = osd + fields[i], word = sx7_get(regs, at, 4);
            sx7_put(regs, at, 4, word ^ 1);
            assert(!sx7b_latch(regs, report, true));
            assert(sx7_get(regs, osd + 0x20, 4) & SX7B_REQUEST);
            assert(!sx7_get(report, SX7A_LATCHED_OVERLAY, 4));
            sx7_put(regs, at, 4, word);
        }
        assert(sx7b_latch(regs, report, true));
        assert(sx7_get(report, 4, 4) == 6);
        assert(sx7_get(report, SX7A_LATCHED_HD_STRIDE, 4) == stride);
        assert(sx7_get(report, SX7A_LATCHED_OVERLAY, 4) == page << 4);
        assert(sx7_get(regs, osd + 0x20, 4) == SX7B_FORMAT);
        assert(sx7b_latch(regs, report, true) && sx7_get(report, 4, 4) == 6);
        /* A stride change without a request cannot become a new latch. */
        if (padded) {
            sx7_put(regs, osd + 0x10, 4, 0x01400140);
            sx7_put(regs, osd + 0x48, 4, 0x01400140);
            assert(!sx7b_latch(regs, report, true));
            assert(!sx7_get(report, SX7A_LATCHED_HD_STRIDE, 4));
            assert(!sx7_get(report, SX7A_LATCHED_OVERLAY, 4));
            sx7_put(regs, osd + 0x10, 4, pitch);
            sx7_put(regs, osd + 0x48, 4, pitch);
        }
        sx7_put(regs, osd + 8, 4, 0xc0000000 | (page + 4));
        sx7_put(regs, osd + 0x58, 4, page + 4);
        sx7_put(regs, osd + 0x20, 4, SX7B_FORMAT | SX7B_REQUEST);
        assert(!sx7b_latch(regs, report, true));
        assert(sx7_get(report, 4, 4) == 4 && !sx7_get(report, SX7A_LATCHED_OVERLAY, 4));
    }
    memset(report, 0, sizeof(report));
    memset(regs, 0, sizeof(regs));
}
#endif

int main(void)
{
#ifdef LUMO_SX7A_488
    scaled_overlay(false);
    scaled_overlay(true);
#endif
#ifdef LUMO_SX7A_488
    const uint32_t first_page = 0x2570000, second_page = 0x25ee900, logo = 0x3300001;
#else
    const uint32_t first_page = 0x1f50000, second_page = 0x1fce900, logo = 0x2cc0001;
#endif
    SX7 device = {regs, report};
    assert(!sx7b_refresh(&device, true));
    const uint32_t fields[] = {0, 4, 8, 0x10, 0x20, 0x30, 0x58};
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t offset = i * 0x800;
        for (unsigned j = 0; j < sizeof(fields) / sizeof(fields[0]); ++j) {
            prepare(offset, i ? logo : first_page);
            uint32_t at = PLANE(offset) + fields[j];
            uint32_t broken = sx7_get(regs, at, 4) ^ 0x10000;
            sx7_put(regs, at, 4, broken);
            assert(!sx7b_refresh(&device, true));
            assert(sx7_get(regs, at, 4) == broken);
            assert(sx7_get(report, 4 * i, 4) == 0);
        }
        memset(regs, 0, sizeof(regs));
    }
    prepare(0, first_page);
    prepare(0x800, logo);
    assert(sx7b_refresh(&device, true));
    assert(sx7_get(report, 0, 4) == 5 && sx7_get(report, 4, 4) == 7);
    assert(sx7_get(regs, SX7_PRIMARY + 0x20, 4) == 0x800017);
    assert(sx7_get(regs, SX7B_OVERLAY + 0x820, 4) == 0x800017);
    for (unsigned i = 0; i < 60; ++i) {
        assert(sx7b_refresh(&device, true));
    }
    assert(sx7_get(report, 0, 4) == 5 && sx7_get(report, 4, 4) == 7);
    prepare(0, second_page);
    sx7_put(regs, SX7_PRIMARY + 0x20, 4, 0x800017);
    assert(sx7b_refresh(&device, true));
    assert(sx7_get(report, 0, 4) == 4);
    prepare(0, second_page);
    assert(sx7b_refresh(&device, true));
    assert(sx7_get(report, 0, 4) == 10 && sx7_get(report, 4, 4) == 7);
    prepare(0, second_page);
    assert(sx7b_refresh(&device, true));
    assert(sx7_get(report, 0, 4) == 14);
    prepare(0, 0x2d4ff00);
    memset(cell(regs, SX7B_OVERLAY + 0x800, 4), 0, 0x800);
    assert(!sx7b_refresh(&device, true));
    assert(sx7_get(report, 0, 4) == 12 && sx7_get(report, 4, 4) == 4);
    /* After the logo, plane two is reprogrammed as a separate 1080p surface. */
    prepare(0, 0x26a7b30);
    memcpy(cell(regs, SX7B_OVERLAY + 0x800, 4), cell(regs, SX7_PRIMARY, 4), 0x5c);
    memset(cell(regs, SX7_PRIMARY, 4), 0, 0x5c);
#ifdef LUMO_SX7A_488
    /* A comparison-board address must not be accepted on the installed board. */
    assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 4);
    uint32_t second = SX7B_OVERLAY + 0x800;
    sx7_put(regs, second, 4, 0x07800100);
    sx7_put(regs, second + 4, 4, 0x0438000c);
    sx7_put(regs, second + 8, 4, 0xc2adf38c);
    sx7_put(regs, second + 0x48, 4, 0x01e001e0);
    sx7_put(regs, second + 0x50, 4, 0x07800100);
    sx7_put(regs, second + 0x54, 4, 0x0438000c);
    sx7_put(regs, second + 0x58, 4, 0x02adf38c);
    const uint32_t plane_fields[] = {0, 4, 8, 0x10, 0x20, 0x30, 0x48, 0x50, 0x54, 0x58};
    for (unsigned i = 0; i < sizeof(plane_fields) / sizeof(plane_fields[0]); ++i) {
        uint32_t at = second + plane_fields[i];
        uint32_t value = sx7_get(regs, at, 4);
        sx7_put(regs, at, 4, value ^ 1);
        assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 4);
        assert(sx7_get(regs, at, 4) == (value ^ 1));
        sx7_put(regs, at, 4, value);
    }
    assert(sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 9);
    assert(sx7_get(report, SX7A_LATCHED_OVERLAY, 4) == 0x2adf38c0);
    assert(sx7_get(regs, second + 0x20, 4) == SX7B_FORMAT);
    /* Both addresses must describe the new page before acknowledging. */
    sx7_put(regs, second + 8, 4, 0xc2bdc594);
    sx7_put(regs, second + 0x20, 4, SX7B_FORMAT | SX7B_REQUEST);
    assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 8);
    assert(sx7_get(regs, second + 0x20, 4) == (SX7B_FORMAT | SX7B_REQUEST));
    sx7_put(regs, second + 0x58, 4, 0x02bdc594);
    assert(sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 13);
    assert(sx7_get(report, SX7A_LATCHED_OVERLAY, 4) == 0x2bdc5940);
    assert(sx7_get(regs, second + 0x20, 4) == SX7B_FORMAT);
    /* A later start shifted the full-size surface. Both addresses changing
     * alone must not select the relocated frame before the next request. */
    sx7_put(regs, second + 8, 4, 0xc2bde554);
    sx7_put(regs, second + 0x58, 4, 0x02bde554);
    assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 12);
    assert(!sx7_get(report, SX7A_LATCHED_OVERLAY, 4));
    sx7_put(regs, second + 0x20, 4, SX7B_FORMAT | SX7B_REQUEST);
    assert(sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 17);
    assert(sx7_get(report, SX7A_LATCHED_OVERLAY, 4) == 0x2bde5540);
    assert(sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 17);
    const uint32_t invalid[] = {0xc2bdc595, 0x82bde554, 0xc2570000, 0xc266d1fc,
                                0xc3300000 - SX7_PAGE_UNITS + 4, 0xcffffffe};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        sx7_put(regs, second + 8, 4, invalid[i]);
        sx7_put(regs, second + 0x58, 4, invalid[i] & 0x0fffffff);
        sx7_put(regs, second + 0x20, 4, SX7B_FORMAT | SX7B_REQUEST);
        assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 16);
        assert(!sx7_get(report, SX7A_LATCHED_OVERLAY, 4));
        assert(sx7_get(regs, second + 0x20, 4) & SX7B_REQUEST);
    }
    /* A 2160p input makes the driver scale the same page to twice the
     * size. Every copy of the larger target has to agree as well. */
    sx7_put(regs, second, 4, 0x0f000100);
    sx7_put(regs, second + 4, 4, 0x0870000c);
    sx7_put(regs, second + 8, 4, 0xc28e4f7c);
    sx7_put(regs, second + 0x50, 4, 0x0f000100);
    sx7_put(regs, second + 0x54, 4, 0x0870000c);
    sx7_put(regs, second + 0x58, 4, 0x028e4f7c);
    const uint32_t larger[] = {0, 4, 0x50, 0x54};
    for (unsigned i = 0; i < sizeof(larger) / sizeof(larger[0]); ++i) {
        uint32_t at = second + larger[i];
        uint32_t value = sx7_get(regs, at, 4);
        sx7_put(regs, at, 4, i & 1 ? 0x0438000c : 0x07800100);
        assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 16);
        sx7_put(regs, at, 4, value);
    }
    assert(sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 21);
    assert(sx7_get(report, SX7A_LATCHED_OVERLAY, 4) == 0x28e4f7c0);
    assert(sx7_get(regs, second + 0x20, 4) == SX7B_FORMAT);
    memset(cell(regs, second, 4), 0, 0x5c);
    /* The direct panel starts at 1080p and can then scale to 4K. */
    prepare(0, first_page);
    memcpy(cell(regs, SX7B_OVERLAY, 4), cell(regs, SX7_PRIMARY, 4), 0x5c);
    sx7_put(regs, SX7_PRIMARY + 0x20, 4, SX7B_REQUEST);
    assert(sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 17);
    assert(sx7_get(regs, SX7B_OVERLAY + 0x20, 4) == SX7B_FORMAT);
    sx7_put(regs, SX7B_OVERLAY + 0x20, 4, SX7B_FORMAT | SX7B_REQUEST);
    sx7_put(regs, SX7B_OVERLAY, 4, 0x0f00010e);
    assert(!sx7b_refresh(&device, true));
    assert(sx7_get(report, 0, 4) == 16);
    sx7_put(regs, SX7B_OVERLAY + 4, 4, 0x0870000c);
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        uint32_t at = SX7B_OVERLAY + fields[i];
        uint32_t value = sx7_get(regs, at, 4);
        sx7_put(regs, at, 4, value ^ 0x10000);
        assert(!sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 16);
        sx7_put(regs, at, 4, value);
    }
    assert(sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 21);
    assert(sx7_get(regs, SX7B_OVERLAY + 0x20, 4) == SX7B_FORMAT);
    assert(sx7_get(regs, SX7_PRIMARY + 0x20, 4) == SX7B_REQUEST);

    /* User Manual switches primary scanout between two browser pages.
     * No new frame can be observed until the complete request latches. */
    memset(regs, 0, sizeof(regs));
    memset(report, 0, sizeof(report));
    prepare(0, 0x29e4144);
    sx7_put(regs, SX7_PRIMARY + 0x48, 4, 0x01e001e0);
    sx7_put(regs, SX7_PRIMARY + 0x50, 4, 0x07800000);
    sx7_put(regs, SX7_PRIMARY + 0x54, 4, 0x04380000);
    for (unsigned i = 0; i < sizeof(plane_fields) / sizeof(plane_fields[0]); ++i) {
        uint32_t at = SX7_PRIMARY + plane_fields[i];
        uint32_t value = sx7_get(regs, at, 4);
        sx7_put(regs, at, 4, value ^ 1);
        assert(!sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 0);
        assert(sx7_get(report, SX7A_LATCHED_PRIMARY, 4) == 0);
        sx7_put(regs, at, 4, value);
    }
    assert(sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 7);
    assert(sx7_get(report, SX7A_LATCHED_PRIMARY, 4) == 0x29e41440);
    assert(!sx7_get(report, SX7A_LATCHED_OVERLAY, 4));
    sx7_put(regs, SX7_PRIMARY + 8, 4, 0xc2a62a48);
    sx7_put(regs, SX7_PRIMARY + 0x58, 4, 0x02a62a48);
    assert(!sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 4);
    assert(!sx7_get(report, SX7A_LATCHED_PRIMARY, 4));
    sx7_put(regs, SX7_PRIMARY + 0x20, 4, SX7B_FORMAT | SX7B_REQUEST);
    assert(sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 11);
    assert(sx7_get(report, SX7A_LATCHED_PRIMARY, 4) == 0x2a62a480);
    assert(sx7_get(regs, SX7_PRIMARY + 0x20, 4) == SX7B_FORMAT);
    const uint32_t invalid_primary[] = {0x29e4145, 0x3300000 - SX7_PAGE_UNITS + 4, first_page - 4};
    for (unsigned i = 0; i < sizeof(invalid_primary) / sizeof(invalid_primary[0]); ++i) {
        prepare(0, invalid_primary[i]);
        assert(!sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 8);
        assert(!sx7_get(report, SX7A_LATCHED_PRIMARY, 4));
    }
    prepare(0, first_page);
    assert(sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 13);
    assert(!sx7_get(report, SX7A_LATCHED_PRIMARY, 4));
    /* Lumo moves a picture by the row that it starts with. Each of these
     * is a page of its own, also inside the two fixed ones. */
    const uint32_t start_rows[] = {1, 540, 1079, 1081, 2159, 2160};
    for (unsigned i = 0; i < sizeof(start_rows) / sizeof(start_rows[0]); ++i) {
        uint32_t page = first_page + start_rows[i] * (7680 / 16);
        prepare(0, page);
        assert(sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 19 + 4 * i);
        assert(sx7_get(report, SX7A_LATCHED_PRIMARY, 4) == page << 4);
    }
    prepare(0, second_page);
    assert(sx7b_refresh(&device, true) && sx7_get(report, 0, 4) == 42);
    assert(!sx7_get(report, SX7A_LATCHED_PRIMARY, 4));
#else
    uint32_t second = SX7B_OVERLAY + 0x800;
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        uint32_t at = second + fields[i];
        uint32_t original = sx7_get(regs, at, 4);
        sx7_put(regs, at, 4, original ^ 0x10000);
        assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 4);
        sx7_put(regs, at, 4, original);
    }
    assert(sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 9);
    assert(sx7_get(regs, second + 0x20, 4) == 0x800017);
    sx7_put(regs, second + 8, 4, 0xc26a7b31);
    sx7_put(regs, second + 0x58, 4, 0x26a7b31);
    sx7_put(regs, second + 0x20, 4, 0x800117);
    assert(!sx7b_refresh(&device, true) && sx7_get(report, 4, 4) == 8);
#endif
    return 0;
}
