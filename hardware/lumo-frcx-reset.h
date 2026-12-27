/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reset line of the FRCX converter, and what the converter remembers.
 *
 * The standby controller holds the converter in reset while its port 1
 * pin 2 is low. The genuine controller program does that at its own start
 * and when the main processor asks for it. The C52 process publishes the
 * port latches in SX7Link.ports. mail_tick() (lumo-sx7.c) passes them here.
 *
 * A held converter answers nothing: lumo-frcx.h refuses its address on the
 * bus, and the screen is dark. After the release every setting from the
 * host is gone except those that frcx_save() has put into the controller
 * link. The panel has power again. For FRCX_START_NS its
 * status byte reads 0 and commands wait in its input, which has room for 32
 * bytes. Then it carries them out. Two starts of a TV took 5.5 and 5.6 s, and
 * the first reply there was the one to a command that had waited.
 * The transfer counters and the master's FIFOs belong to the SX7's side of
 * the bus and go on. The plugged cable and its signal stay outside, so
 * frcx_input() sees the receiver switched off and lets the signal go. */
#ifndef LUMO_FRCX_RESET_H
#define LUMO_FRCX_RESET_H

#include "lumo-frcx.h"

#define FRCX_RESET_PIN 0x400u  /* port 1 pin 2 in SX7Link.ports */
#define FRCX_START_NS INT64_C(5550000000)

/* Start with what an earlier start of this session has saved. */
static inline void frcx_restore(SX7Frcx *f, SX7ConverterFlash *flash)
{
    f->flash = flash;
    if (flash->saved) {
        memcpy(f->checksum, flash->checksum, sizeof(f->checksum));
        backlight_command(&f->backlight, BACKLIGHT_CURRENT, flash->current, sizeof(flash->current));
        backlight_command(&f->backlight, BACKLIGHT_TABLE, flash->table, sizeof(flash->table));
    }
}

static inline void frcx_forget(SX7Frcx *f, uint8_t *page)
{
    uint32_t changes = f->backlight.changes + 1, colors = f->settings.changes + 1;

    f->status = 0;
    f->length = f->size = f->position = 0;
    f->active = f->addressed = f->oversized = false;
    memset(f->slots, 0, sizeof(f->slots));
    memset(page + FRCX_COUNT + 32, 0, FRCX_SLOTS * FRCX_RECORD);
    f->blank_argb = f->blank_requests = f->cover_seen = 0;
    f->osd_plane = f->osd_on = f->osd_off = f->osd_on_ms = f->osd_off_ms = 0;
    f->osd_source = f->osd_sources = f->osd_blanks = f->osd_factor = 0;
    f->route = f->ssr_size = f->accepted = 0;
    f->hdmi_on = f->screen_off = f->interrupt = false;
    f->polls = f->lamps = f->pending = f->announced = 0;
    f->waiting = 0;
    f->low_latency = false;
    f->sampled = 0;
    f->status_left = f->timing_left = 0;
    f->drive_at = f->wake_until = f->lock_at = 0;
    f->lanes = 0;
    f->unmeasured = false;
    memset(f->edid, 0, sizeof(f->edid));
    memset(&f->caps, 0, sizeof(f->caps));
    memset(f->checksum, 0, sizeof(f->checksum));
    memset(&f->backlight, 0, sizeof(f->backlight));
    f->backlight.changes = changes;
    memset(&f->settings, 0, sizeof(f->settings));
    f->settings.changes = colors;
    f->named = 0;
    if (f->flash) {
        frcx_restore(f, f->flash);
    }
}

/* The controller's port latches, 0 before it has run. True after a change
 * of the line, when the caller publishes the converter's state. */
static inline bool frcx_reset_line(SX7Frcx *f, uint32_t ports, uint8_t *page, int64_t now)
{
    bool held = ports && !(ports & FRCX_RESET_PIN);

    if (held == f->held) {
        return false;
    }
    f->held = held;
    frcx_forget(f, page);
    if (!held) {
        /* The program starts with the panel's power list. */
        f->panel_off = false;
        f->releases++;
        f->ready_at = now + FRCX_START_NS;
    }
    return true;
}

#endif
