/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SX7 ARGB buffer switches. The owner of these registers is the
 * virtual display device. Its host-only counter is not mapped into the guest. */
#ifndef LUMO_SX7_FLIP_H
#define LUMO_SX7_FLIP_H

#define SX7B_OVERLAY 0xf9540000u
#define SX7B_REQUEST 0x100u
#define SX7B_FORMAT 0x800017u
#ifdef LUMO_SX7A_488
/* The installed SX7A driver submits its 1080p pages on the separate OSD
 * block, with a 1080p target for the frame-rate converter link. The logo
 * plane keeps the shared overlay address. */
#define SX7_PRIMARY 0xf9500000u
#define SX7_TARGET_X 1920u
#define SX7_TARGET_Y 1080u
#define SX7_LOGO_SLOT 0xc3300001u
#define SX7_FIRST_SLOT 0x2570000u
/* Low bits of the host overlay counter. The logo uses 3 and an
 * ordinary 1080p page uses 1. The source size travels with the latch. */
#define SX7A_OVERLAY_720 2u
/* Each plane can use a surface allocated at runtime. Keep
 * the completed byte addresses beside the other host-only reports, in a
 * separate page from the execution, timer and converter observations. */
#define SX7A_LATCHED_OVERLAY 0x5000u
#define SX7A_LATCHED_PRIMARY 0x5004u
#define SX7A_LATCHED_HD_STRIDE 0x5008u /* Bytes between 720p rows, zero for other slots. */
#else
#define SX7_PRIMARY SX7B_OVERLAY
#define SX7_TARGET_X 3840u
#define SX7_TARGET_Y 2160u
#define SX7_LOGO_SLOT 0xc2cc0001u
#define SX7_FIRST_SLOT 0x1f50000u
#endif
#define SX7_PAGE_UNITS (1920u * 1080u * 4u / 16u)
#define SX7_SECOND_SLOT (SX7_FIRST_SLOT + SX7_PAGE_UNITS)

static unsigned sx7b_slot(uint8_t *bus, uint32_t osd, uint32_t base, bool secondary)
{
    uint32_t pitch = sx7_get(bus, osd + 0x10, 4);
    uint32_t size = sx7_get(bus, osd + 0x30, 4);
    if (sx7_get(bus, osd + 0x58, 4) != (base & 0x0fffffffu)) {
        return 0;
    }
    if (secondary && base == SX7_LOGO_SLOT) {
        return pitch == 0x00780078 && size == 0x01e0010e &&
               sx7_get(bus, osd, 4) == 0x03c006a0 && sx7_get(bus, osd + 4, 4) == 0x021c0336 ? 3 : 0;
    }
    unsigned width = SX7_TARGET_X, height = SX7_TARGET_Y;
    bool known = pitch == 0x01e001e0 && size == 0x07800438;
#ifdef LUMO_SX7A_488
    /* The driver scales a 1080p page to the mixer's active picture on
     * both planes of the shared block. That is 1080p or 2160p, whichever
     * the current input uses. Recovery always asks for 2160p. */
    if (osd - SX7B_OVERLAY < 0x1000 && sx7_get(bus, osd, 4) >> 16 == 3840) {
        width = 3840;
        height = 2160;
    }
    /* Profile 488's overlay describes 720p using either a packed page
     * or the top left of a 1080p buffer. The high half is the active row
     * and the low half is its storage pitch, both in 16-byte units. */
    uint32_t units = SX7_PAGE_UNITS;
    unsigned dynamic_slot = secondary ? 1u : 3u;
    if (secondary && size == 0x050002d0 && (pitch == 0x01400140 || pitch == 0x014001e0)) {
        uint32_t scale = width == 1920 ? 0x02ab02aa : 0x01550155;
        known = sx7_get(bus, osd + 0x14, 4) == scale;
        units = (pitch & 0xffff) * 720;
        dynamic_slot = SX7A_OVERLAY_720;
    }
#endif
    if (!known || sx7_get(bus, osd, 4) >> 16 != width ||
        sx7_get(bus, osd + 4, 4) >> 16 != height) {
        return 0;
    }
#ifdef LUMO_SX7A_488
    /* EGL switches the logo plane and Chromium submits its own buffers
     * on the primary converter plane. Keep the two fixed TV pages in
     * slots 1 and 2. Slot 3 on the primary plane needs an exact address. */
    if (secondary || (osd == SX7_PRIMARY && (base & 0x0fffffffu) != SX7_FIRST_SLOT &&
                      (base & 0x0fffffffu) != SX7_SECOND_SLOT)) {
        /* Accept 64-byte-aligned surfaces wholly in the graphics pool
         * in front of the reserved logo area. The overlay's lie behind
         * the two primary pages. A primary page can start at any row of
         * them, too: the driver's switch takes an address in steps of 16
         * bytes, and Lumo moves its picture by whole rows that way.
         * Both rectangle copies and both address fields must agree. */
        uint32_t page = base & 0x0fffffffu;
        uint32_t lowest = secondary ? SX7_SECOND_SLOT + SX7_PAGE_UNITS : SX7_FIRST_SLOT;
        uint32_t x = width << 16 | (secondary ? 0x100 : 0);
        uint32_t y = height << 16 | (secondary ? 12 : 0);
        if ((base & 0xf0000003u) != 0xc0000000u ||
            page < lowest ||
            page + units > 0x3300000u ||
            sx7_get(bus, osd, 4) != x || sx7_get(bus, osd + 4, 4) != y ||
            sx7_get(bus, osd + 0x48, 4) != pitch ||
            sx7_get(bus, osd + 0x50, 4) != x || sx7_get(bus, osd + 0x54, 4) != y) {
            return 0;
        }
        return dynamic_slot;
    }
#else
    if (secondary) {
        return base == 0xc26a7b30 ? 1 : 0;
    }
#endif
    base &= 0x0fffffffu;
    return base == SX7_FIRST_SLOT ? 1 : base == SX7_SECOND_SLOT ? 2 : 0;
}

#ifdef LUMO_SX7A_488
/* Is the primary page in the separate menu block? The direct path leaves
 * that block without a format and shows the page in the shared one. */
static bool sx7a_menu_page(uint8_t *bus)
{
    return sx7_get(bus, SX7_PRIMARY + 0x20, 4) & ~SX7B_REQUEST;
}
#endif

static bool sx7b_latch(uint8_t *bus, uint8_t *video, bool secondary)
{
    uint32_t osd = secondary ? SX7B_OVERLAY + 0x800 : SX7_PRIMARY;
#ifdef LUMO_SX7A_488
    if (!secondary && !sx7a_menu_page(bus)) {
        osd = SX7B_OVERLAY;
    }
#endif
    const uint32_t index = secondary ? 4 : 0;
    uint32_t control = sx7_get(bus, osd + 0x20, 4);
    uint32_t prior = sx7_get(video, index, 4);
    uint32_t base = 0;
    unsigned slot = 0;
    if ((control & ~SX7B_REQUEST) == SX7B_FORMAT) {
        base = sx7_get(bus, osd + 8, 4);
        slot = sx7b_slot(bus, osd, base, secondary);
    }
#ifdef LUMO_SX7A_488
    {
        uint32_t word = secondary ? SX7A_LATCHED_OVERLAY : SX7A_LATCHED_PRIMARY;
        bool dynamic = secondary ? (slot == 1 || slot == SX7A_OVERLAY_720) : slot == 3;
        uint32_t address = dynamic ? base << 4 : 0;
        uint32_t latched = sx7_get(video, word, 4);
        /* A pending descriptor must never change how the reader walks
         * the rows of the previous page, even at the same base address. */
        uint32_t stride = secondary && slot == SX7A_OVERLAY_720 ?
                          (sx7_get(bus, osd + 0x10, 4) & 0xffff) << 4 : 0;
        uint32_t old_stride = secondary ? sx7_get(video, SX7A_LATCHED_HD_STRIDE, 4) : 0;
        if (address && !(control & SX7B_REQUEST) &&
            (latched != address || stride != old_stride || (prior & 3) != slot)) {
            slot = 0;
        }
        if (old_stride != (slot ? stride : 0)) {
            sx7_put(video, SX7A_LATCHED_HD_STRIDE, 4, slot ? stride : 0);
        }
        if (latched != (slot ? address : 0)) {
            sx7_put(video, word, 4, slot ? address : 0);
        }
    }
#endif
    /* The stock driver sets bit 8 after programming both address fields and
     * waits for that same bit to clear. Do not clear bit 23 on a flip. */
    if (slot && (control & SX7B_REQUEST)) {
        sx7_put(bus, osd + 0x20, 4, control & ~SX7B_REQUEST);
        sx7_put(video, index, 4, ((prior + 4) & ~3u) | slot);
        return true;
    }
    if (!slot || (prior & 3) != slot) {
        if (prior & 3) {
            sx7_put(video, index, 4, prior & ~3u);
        }
        return false;
    }
    return true;
}

/* A frame of the picture mixer. Returns whether anything is on screen, which
 * is how the model tells that the mixer runs. Without `primary` the menu
 * block switches that page on a raster of its own (lumo-blend.h), and only
 * its last result counts here. */
static bool sx7b_refresh(SX7 *s, bool primary)
{
    bool page = primary ? sx7b_latch(s->registers, s->video, false)
                        : (sx7_get(s->video, 0, 4) & 3) != 0;
    bool secondary = sx7b_latch(s->registers, s->video, true);
    return page || secondary || sx7_panel_flags(s->registers);
}

#endif
