/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Each CPU owns a separate group of host-only counters. Never export
 * command words, data, program counters or register addresses. */
#ifndef LUMO_MEDIA_STATS_H
#define LUMO_MEDIA_STATS_H

#define SX7_DISPLAY_STATS 0x6600u
#define SX7_AV_STATS      0x6680u
#define SX7_MEDIA_V1      0x3154414du
#define SX7_DISPLAY_INBOX 0x15024058u
#define SX7_AV_INBOX      0x15024038u

enum {
    MEDIA_RAISES = 4, MEDIA_TIMERS = 8, MEDIA_TIMER_CLEARS = 12,
    MEDIA_READS = 16, MEDIA_CLEARS = 20, MEDIA_PORTS = 24,
    MEDIA_COALESCED = MEDIA_PORTS + 3 * 16
};

static unsigned media_base(const SX7Media *s)
{
    return s->display ? SX7_DISPLAY_STATS : SX7_AV_STATS;
}

static void media_add(SX7Media *s, unsigned field, uint32_t count)
{
    if (s->video) {
        uint32_t offset = media_base(s) + field;
        sx7_put(s->video, offset, 4, sx7_get(s->video, offset, 4) + count);
    }
}

static void media_count(SX7Media *s, unsigned field)
{
    media_add(s, field, 1);
}

static uint32_t media_inbox(const SX7Media *s)
{
    return s->display ? SX7_DISPLAY_INBOX : SX7_AV_INBOX;
}

static void media_message(SX7Media *s, uint32_t reg, unsigned size, bool write, uint32_t value)
{
    /* Count complete CPU accesses only. Polling the interrupt lines
     * must never look like a guest read. Check before the store. */
    if (size != 4 || (reg & 3) || reg - media_inbox(s) >= 16) {
        return;
    }
    if (!write && (value >> 31)) {
        media_count(s, MEDIA_READS);
    } else if (write && !(value >> 31) && (sx7_get(s->registers, reg, 4) >> 31)) {
        media_count(s, MEDIA_CLEARS);
    }
}

/* Three ports share a 16-bit AV register file. The upper half of a
 * request selects the register. Status bits 2, 5 and 8 latch until
 * the AV guest consumes the corresponding response. No audio samples. */
#define AV_PORT 0x11004000u

static void av_access(SX7Media *s, uint32_t reg, unsigned size, bool write, uint32_t *value)
{
    uint32_t offset = reg - AV_PORT;
    if (s->display || size != 4 || offset < 4 || offset > 24 || (offset & 3)) {
        return;
    }
    unsigned index = (offset - 4) / 8;
    unsigned field = MEDIA_PORTS + index * 16;
    uint16_t addr = *value >> 16;
    uint32_t status = sx7_get(s->registers, AV_PORT, 4);
    uint32_t bit = 1u << (index * 3 + 2);
    if (offset & 4) {
        if (write) {
            s->avbank[addr] = (uint16_t)*value;
            media_count(s, field);
        }
    } else if (write) {
        *value = (*value & 0xffff0000u) | s->avbank[addr];
        sx7_put(s->registers, AV_PORT, 4, status | bit);
        media_count(s, field + 4);
        if (status & bit) {
            media_count(s, field + 12);
        }
    } else {
        sx7_put(s->registers, AV_PORT, 4, status & ~bit);
        if (status & bit) {
            media_count(s, field + 8);
        }
    }
}

#endif
