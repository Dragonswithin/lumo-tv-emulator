/* SPDX-License-Identifier: GPL-2.0-or-later */
/* FRCX frame-rate converter of the SX7A 488 board, as its host sees it on
 * the I2C master that stock Linux names i2c-1. The stock display library
 * addresses the converter at 0x36 through three sub-addresses: it writes a
 * command frame to 2, polls a status byte at 1 and reads the reply as a
 * stream from 0.
 *
 * This protocol endpoint runs no FRCX firmware
 * and drives no panel, SPI port or reset line,
 * though lumo-backlight.h works out how bright the panel would be lit
 * and lumo-picture.h which picture settings apply,
 * and it reports its own boot as finished as soon as it answers. It
 * answers the echo, boot status, poll counter, HDMI 5 voltage and
 * events, programmable EDID, input timing and parameter queries. It
 * announces the events in the host's mask on an input pin of the SX7
 * (lumo-i2c.h passes the pulse to lumo-gpio.h). Of the events that the
 * stock library knows, it has HDMI 5 power and signal changes, not the
 * latency, blue screen and panel link ones. The
 * unprotected source monitor follows the video source and screen cover.
 * It keeps the checksum of the backlight settings, and with FRCX_SAVE the
 * settings too, in the controller link for the next start of the session.
 * With HDR it halves the graphics layer that it adds, unless the guest names
 * another factor. Turning the display on or off (0x011c) also opens or closes the video
 * cover, and 0x0127 takes the panel's power until the converter starts
 * again. lumo-frcx-reset.h follows its reset line, and
 * lumo-frcx-timing.h describes the signal of the shown source.
 * The guest names the number of V-by-One lanes (0x050d). A TV's converter
 * saw no signal at 1080p60 over 8 lanes instead of 2. frcx_unlocked()
 * assumes the same for every other wrong number. Until the first command
 * the converter is taken to find the number out by itself. After a change
 * of the number a TV's converter saw nothing for two seconds, though the main
 * chip sent the picture, and saw it once FRCX_MEASURE_LANES had come. The first
 * number after a start is taken to need no measurement, which is not known.
 * lumo-frcx-commands.h lists the commands and their reply sizes. Other
 * replies are zero-filled at the requested size or empty when the host
 * expects none.
 *
 * lumo-i2c.h owns the bus registers, timing and interrupt. It hands this
 * file the FIFO bytes and one command at a time. The counters in the host
 * page hold command numbers, sizes, counts, the video blanking palette
 * index and the command number that a read-back request names. */
#ifndef LUMO_FRCX_H
#define LUMO_FRCX_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "lumo-source.h"
#include "lumo-edid.h"
#include "lumo-pattern.h"
#include "lumo-backlight.h"
#include "lumo-picture.h"
#include "lumo-link.h"
#include "lumo-format.h"
#include "lumo-frcx-commands.h"
#include "lumo-frcx-timing.h"

/* lumo-i2c.h numbers the masters by register block. The 0xf502d000 block
 * is its port 2 and stock Linux's i2c-1, shared with the TAS5707. */
#define FRCX_PORT 2u
#define FRCX_ADDRESS 0x36u
#define FRCX_FIFO 32u
#define FRCX_START 2u
#define FRCX_STOP 4u
#define FRCX_NEXT 8u
#define FRCX_COMMANDS (FRCX_START | FRCX_STOP | FRCX_NEXT)

#define FRCX_SUB_REPLY 0u
#define FRCX_SUB_STATUS 1u
#define FRCX_SUB_COMMAND 2u
#define FRCX_HEAD 0xfeu
#define FRCX_READY 2u
#define FRCX_FRAME 16384u /* The host's own transmit buffer. */
#define FRCX_REPLY 260u   /* Largest reply the host requests. */
#define FRCX_KEPT 8u      /* Parameter bytes kept for a later read-back. */

/* Host page: seven counters, the blanking state, then one 12-byte record per
 * slot holding the command, its argument, the last parameter size and a
 * count. */
#define FRCX_COUNT 12288u
#define FRCX_SLOTS 64u
#define FRCX_RECORD 12u
#define FRCX_SCREEN (FRCX_COUNT + 32u + FRCX_SLOTS * FRCX_RECORD)
/* Screen state for the renderer. A lost main signal hides the video
 * and its graphics, while layer 2 reaches the converter independently. */
#define FRCX_SCREEN_OFF 1u
#define FRCX_MAIN_LOST 2u
#define FRCX_ACTIVITY (FRCX_SCREEN + 4u)
#define FRCX_ACTIVITY_V1 0x31435246u
#define FRCX_OSD (FRCX_ACTIVITY + 28u)
#define FRCX_OSD_V1 0x3144534fu
#define FRCX_BACKLIGHT (FRCX_OSD + 44u)
/* Bit 0: the guest has switched the panel off for good. Bit 1: held in
 * reset. Bits 15:8: the picture rate that the guest named for the lamps, 0
 * for none. Bits 31:16: releases from reset. */
#define FRCX_PANEL (FRCX_BACKLIGHT + 4u * BACKLIGHT_REPORT)
#define FRCX_PICTURE (FRCX_PANEL + 4u)
/* The color format that the guest has named for the shown source, 0 for
 * none, and in bits 15:8 the one that this source has: the one at HDMI 5, or
 * the main chip on its lines. Both count as frcx_encoding() does. */
#define FRCX_NAMED (FRCX_PICTURE + 4u * PICTURE_REPORT)
/* The lanes that the guest named, 0 for none, with FRCX_UNMEASURED while the
 * converter has not measured a changed number. Bits 15:8: the lanes that the
 * main chip's picture needs. Bits 31:16: writes to the converter's flash. */
#define FRCX_LINE (FRCX_NAMED + 4u)
#define FRCX_UNMEASURED 0x80u
/* The factor for the colors of the graphics layer that the converter adds,
 * with FRCX_FACTOR_SET, or 0 before a command names one. FRCX_FACTOR_FULL
 * shows the layer as it is. */
#define FRCX_FACTOR (FRCX_LINE + 4u)
#define FRCX_FACTOR_SET 0x80000000u
#define FRCX_FACTOR_FULL 0x800u
#define FRCX_FACTOR_HDR 0x400u

typedef struct {
    uint16_t command, argument, size;
    uint32_t count;
    uint8_t kept[FRCX_KEPT];
} SX7FrcxSlot;

typedef struct {
    /* One bus command and the master's two FIFOs. */
    uint8_t tx[FRCX_FIFO], rx[FRCX_FIFO];
    unsigned count, first, remaining;
    uint8_t command, wire, receive;
    bool active, reading, overrun;
    /* The message in progress and what the host can read: up to FRCX_FIFO
     * bytes that it left unread, then the last reply. */
    uint8_t sub, status;
    bool addressed, oversized;
    unsigned length, size, position;
    uint8_t frame[FRCX_FRAME], reply[FRCX_FIFO + 4 + FRCX_REPLY];
    SX7FrcxSlot slots[FRCX_SLOTS];
    uint32_t frames, echoes, malformed, status_reads, reply_bytes, rejected, untracked;
    uint32_t main_requests, hdmi5_requests, watchdog_queries, placeholders;
    uint32_t timing_reads, signal_reads;
    uint32_t blank_argb, blank_requests;
    /* Requests to the converter, independent of the SX7 mixer gates.
     * Zero means no recognized request. Codes on the wire are biased
     * by one so an explicit off or source zero remains distinguishable. */
    uint32_t osd_plane, osd_on, osd_off, osd_on_ms, osd_off_ms;
    uint32_t osd_source, osd_sources, osd_blanks;
    uint32_t osd_factor; /* FRCX_FACTOR */
    uint32_t route, ssr_size, accepted, cover_seen;
    uint32_t *monitor;
    uint32_t presented, sequence, publication;
    uint64_t picture;
    bool cable_seen, cable_power, hdmi_on, screen_off, panel_off, held;
    bool dvi;                   /* the source at HDMI 5 sends no packets */
    int64_t ready_at;           /* end of the start after a release */
    int64_t lock_at;            /* the receiver of HDMI 5 can find a signal, 0 while it is off */
    uint16_t flash_writes;
    uint8_t lanes;              /* as FRCX_LANES named them, 0 for none */
    bool unmeasured;            /* their number changed since FRCX_MEASURE_LANES */
    uint8_t input[FRCX_FIFO], waiting; /* commands that arrived before it */
    bool low_latency;           /* as FRCX_LOW_LATENCY asked */
    uint16_t releases;
    uint8_t polls, lamps;
    uint8_t tags[6], values[6], pending;
    uint8_t announced; /* the host's mask, one bit per event tag */
    bool interrupt;
    uint32_t delivered, sampled;
    uint32_t hdmi_status;
    unsigned status_left, timing_left;
    SX7Receiver hdmi;
    int64_t drive_at;
    int64_t wake_until; /* the end of a FRCX_HDMI_ON, or 0 */
    uint8_t edid[260];
    SX7Edid caps;
    SX7Backlight backlight;
    SX7Picture settings;
    uint8_t named; /* FRCX_NAMED */
    uint8_t *bus;  /* registers of the main chip. Set by the owner */
    uint8_t checksum[4];        /* of the backlight settings, as the guest calculated it */
    SX7ConverterFlash *flash;   /* NULL without a controller link */
} SX7Frcx;

/* The ARM display library samples the HDMI 5 power byte at startup.
 * Its 32-byte event reader walks six tags and the corresponding
 * little-endian words from the end towards the beginning. Keep the
 * most recent six edges so the final level always survives a burst.
 * An event in the host's mask also asks for a pulse on the pin. Before
 * the first mask, or outside it, the host only finds it when it asks. */
static void frcx_event(SX7Frcx *f, uint8_t tag, uint8_t value)
{
    memmove(f->tags + 1, f->tags, sizeof(f->tags) - 1);
    memmove(f->values + 1, f->values, sizeof(f->values) - 1);
    f->tags[0] = tag;
    f->values[0] = value;
    f->interrupt |= (f->announced >> tag) & 1;
    if (f->pending < sizeof(f->tags)) {
        f->pending++;
    }
}

static void frcx_cable(SX7Frcx *f, bool powered)
{
    if (f->cable_seen && powered != f->cable_power) {
        frcx_event(f, FRCX_HOTPLUG, powered);
    }
    f->cable_power = powered;
    f->cable_seen = true;
}

static void frcx_input(SX7Frcx *f, uint32_t source, int64_t now)
{
    uint32_t before = f->hdmi.stable;
    bool connected = f->cable_power && (f->caps.flags & SX7A_EDID_VALID);
    if (f->wake_until && now >= f->wake_until) {
        f->hdmi_on = false;
        f->wake_until = 0;
    }
    if (!f->hdmi_on) {
        f->lock_at = 0;
    } else if (!f->lock_at) {
        f->lock_at = now + FRCX_LOCK_NS;
    }
    if (!sx7a_drive(&f->drive_at, connected, now) || !f->hdmi_on || now < f->lock_at) {
        source = 0;
    }
    if (sx7a_sample(&f->hdmi, 4, source, now) != before) {
        f->sampled = 0;
        f->timing_left = 0;
        f->named = f->route == 6 ? 0 : f->named;
        if (f->route == 6) { /* its program watches the shown source */
            frcx_event(f, FRCX_SIGNAL, 0);
        }
    }
}

/* 8 lanes carry 4K, 4 carry 1080p at 100 and 120 Hz, 2 the rest, as the stock
 * display library sets them. 0 without a picture from the main chip. */
static unsigned frcx_lanes_needed(const SX7Frcx *f)
{
    SX7PanelSignal signal = f->bus ? sx7a_panel_signal(f->bus) : (SX7PanelSignal){0};
    return !signal.width ? 0 : signal.width > 1920 ? 8 : signal.rate >= 100 ? 4 : 2;
}

/* The converter shows the main chip but finds no signal on the named lanes,
 * or has not measured them yet. */
static bool frcx_unlocked(const SX7Frcx *f)
{
    unsigned needed = frcx_lanes_needed(f);
    /* Even an automatically selected lane count needs a running raster.
     * A locked HDMI receiver alone cannot drive this link. */
    return f->route == 5 && f->bus && (!needed || (f->lanes && (f->unmeasured || f->lanes != needed)));
}

/* The format of the source at HDMI 5, 0 while it is not shown. */
static unsigned frcx_own_format(const SX7Frcx *f)
{
    return f->route == 6 && f->hdmi.stable ? SX7A_COLOR(f->hdmi.stable) + 1 : 0;
}

static uint32_t frcx_colors(const SX7Frcx *f)
{
    return f->named | (f->route == 5 && f->bus ? sx7a_panel_color(f->bus) : frcx_own_format(f)) << 8;
}

/* FrcGetHDMIStatus and the main receiver populate the same host structure.
 * Use the latter's color enumeration and integer kHz convention. The
 * converter has no observed interface for the main receiver's N and CTS. */
static void frcx_status_input(SX7Frcx *f, uint32_t selected, bool edge)
{
    static const uint32_t colors[] = {1, 3, 2, 5};
    uint32_t word = f->hdmi.stable;
    if (word) {
        unsigned mode = f->dvi ? 0 : sx7a_sound_mode(selected, sx7a_offered(f->caps.stereo, f->caps.channels));
        if (!edge && mode != ((f->hdmi_status >> 16) & 15)) {
            mode = 0;
        }
        word |= colors[SX7A_COLOR(word)] << 28;
        word |= (sx7a_sound_hz(mode) / 1000) << 20 | mode << 16;
    }
    if (word != (f->hdmi_status & ~FRCX_STATUS_READ)) {
        f->status_left = 0;
        f->hdmi_status = word;
    }
}

/* Slots fill in arrival order and are never reused. A command that finds
 * the table full is still answered and is counted as untracked. */
static SX7FrcxSlot *frcx_slot(SX7Frcx *f, unsigned command, unsigned argument, bool create)
{
    for (unsigned i = 0; i < FRCX_SLOTS; i++) {
        SX7FrcxSlot *slot = &f->slots[i];
        if (!slot->count) {
            if (!create) {
                return NULL;
            }
            slot->command = command;
            slot->argument = argument;
            return slot;
        }
        if (slot->command == command && slot->argument == argument) {
            return slot;
        }
    }
    return NULL;
}

/* The converter keeps its settings in flash. The stock software compares the
 * checksum at each start and sends the backlight table and the LED current
 * only if it differs. Those three are kept here. The TV's converter saves
 * every setting, but the stock software sends the others again anyway. */
static void frcx_save(const SX7Frcx *f)
{
    SX7ConverterFlash *flash = f->flash;
    if (!flash || !f->backlight.tables) {
        return;
    }
    memcpy(flash->checksum, f->checksum, sizeof(flash->checksum));
    memcpy(flash->current, f->backlight.current, sizeof(flash->current));
    for (unsigned i = 0; i < BACKLIGHT_WORDS; i++) {
        flash->table[2 * i] = f->backlight.table[i];
        flash->table[2 * i + 1] = f->backlight.table[i] >> 8;
    }
    flash->saved = 1;
}

static void frcx_ignore(SX7Frcx *f)
{
    /* The host times out on a frame the converter did not accept. */
    f->malformed++;
}

/* Queue a reply. The converter's program drops its own queue first, but
 * not what the FIFO of its bus unit already holds, so a host that left a
 * reply unread finds that part in front of the next one. */
static void frcx_answer(SX7Frcx *f, uint8_t sequence, const uint8_t *data, unsigned bytes)
{
    unsigned kept = f->size - f->position;
    kept = kept < FRCX_FIFO ? kept : FRCX_FIFO;
    memmove(f->reply, f->reply + f->position, kept);
    memcpy(f->reply + kept, (uint8_t[]){FRCX_HEAD, sequence, bytes, bytes >> 8}, 4);
    memcpy(f->reply + kept + 4, data, bytes);
    f->position = 0;
    f->size = kept + 4 + bytes;
}

/* A complete write to the command sub-address: FE, sequence, command,
 * size and parameters. A command above 0x00ff adds one to the size and
 * ends with the byte sum of everything after the FE. */
static void frcx_execute(SX7Frcx *f, int64_t now)
{
    const uint8_t *m = f->frame;
    f->status_left = f->timing_left = 0;
    if (now < f->ready_at || f->waiting) {
        /* The program is not running yet. Its input keeps the first bytes.
         * What happens to a command without room is an assumption. */
        if (f->waiting + f->length <= sizeof(f->input)) {
            memcpy(f->input + f->waiting, m, f->length);
            f->waiting += f->length;
        }
        return;
    }
    if (f->oversized || f->length < 6 || m[0] != FRCX_HEAD) {
        frcx_ignore(f);
        return;
    }
    unsigned command = m[2] | m[3] << 8, size = m[4] | m[5] << 8;
    if (f->length != size + 6u) {
        frcx_ignore(f);
        return;
    }
    if (command >> 8) {
        uint8_t sum = 0;
        if (!size) {
            frcx_ignore(f);
            return;
        }
        size--;
        for (unsigned i = 1; i < size + 6; i++) {
            sum += m[i];
        }
        if (sum != m[size + 6]) {
            frcx_ignore(f);
            return;
        }
    }
    const uint8_t *parameters = m + 6;
    /* FrcSetHDMIEDID sends a 32-bit little-endian length followed by
     * the two blocks. FrcGetHDMIEDID trusts that length for its copy.
     * Never install a partial table or return an out-of-bounds length. */
    if (command == FRCX_SET_EDID &&
        (size != sizeof(f->edid) || memcmp(parameters, "\0\1\0\0", 4))) {
        frcx_ignore(f);
        return;
    }
    if (command == FRCX_ECHO && size != 1) {
        frcx_ignore(f);
        return;
    }
    f->frames++;
    if (command == FRCX_ECHO) {
        f->echoes++;
        f->status = parameters[0];
        return;
    }
    /* FrcSetScreenCoverColor passes the ARGB word in network byte order
     * to cmd_output_setvideoblank. This is video underneath the OSD. The
     * converter ignores it while the display is off. */
    if (command == FRCX_VIDEO_BLANK && size == 4 && !f->screen_off) {
        f->blank_argb = (uint32_t)parameters[0] << 24 | (uint32_t)parameters[1] << 16 |
                        (uint32_t)parameters[2] << 8 | parameters[3];
        f->blank_requests++;
    }
    /* libDisplay passes one byte for the converter plane, four for
     * separate blanking, and a selector, a word and 64 bytes of window
     * data for the OSD input. Only retain recognized selector codes.
     * None of these requests establishes the SX7 plane priority. */
    if (command == FRCX_OSD_PLANE && size == 1 && parameters[0] <= 1) {
        f->osd_plane = parameters[0] + 1u;
        if (parameters[0]) {
            f->osd_on++;
            f->osd_on_ms = now / 1000000;
        } else {
            f->osd_off++;
            f->osd_off_ms = now / 1000000;
        }
    } else if (command == FRCX_OSD_BLANK && size == 4) {
        f->osd_blanks++;
    } else if (command == FRCX_OSD_SOURCE && size == 69) {
        f->osd_sources++;
        f->osd_source = !memcmp(parameters + 1, "\0\0\0\0", 4) &&
                        (parameters[0] <= 1 || parameters[0] == 12) ? parameters[0] + 1u : 0;
    } else if (command == FRCX_OSD_STRENGTH && size == 4) {
        uint32_t factor = parameters[0] | parameters[1] << 8 | parameters[2] << 16 | (uint32_t)parameters[3] << 24;
        f->osd_factor = FRCX_FACTOR_SET | (factor < 0xfffu ? factor : 0xfffu);
    } else if (command == BACKLIGHT_HDR && size == 1) {
        /* The converter's program halves the layer at once. A TV's panel was not measured. */
        f->osd_factor = FRCX_FACTOR_SET | (parameters[0] ? FRCX_FACTOR_HDR : FRCX_FACTOR_FULL);
    }
    /* FrcSetMPSource takes a byte and a 32-bit argument. The 488
     * firmware selects 5 for the main chip, 6 for the HDMI 5 receiver.
     * Retain only the enumerated input for a known routing command. */
    if (command == FRCX_MP_SOURCE) {
        uint8_t before = f->route;
        f->route = size == 5 && !memcmp(parameters + 1, "\0\0\0\0", 4) &&
                   (parameters[0] == 5 || parameters[0] == 6) ? parameters[0] : 0;
        f->main_requests += f->route == 5;
        f->hdmi5_requests += f->route == 6;
        f->accepted = f->ssr_size = f->named = 0;
        /* A new choice switches the receiver of HDMI 5 by itself. */
        if (f->route != before) {
            f->hdmi_on = f->route == 6;
            f->wake_until = 0;
        }
    }
    /* It overrules what the converter knows, until the next choice of a
     * source or a new signal. Nothing changes for a format already in use. */
    if (command == FRCX_DATA_FORMAT && size == 1 && f->route) {
        unsigned used = f->named ? f->named : frcx_own_format(f);
        if (frcx_encoding(parameters[0], false) != used) {
            f->named = frcx_encoding(parameters[0], f->route == 6);
        }
    }
    /* Last two uint16 arguments of FrcSetPictureSSRMode. The guest
     * sends these downstream of capture. Zero values also occur, e.g.
     * at 1080p120. They are a diagnostic, never a lock or mode request. */
    if (command == FRCX_SSR && size == 10) {
        f->ssr_size = parameters[6] | (parameters[7] << 8) |
                      (parameters[8] << 16) | ((uint32_t)parameters[9] << 24);
    }
    backlight_command(&f->backlight, command, parameters, size);
    picture_command(&f->settings, command, parameters, size);
    bool lookup = command == FRCX_PARAMETERS && size == 2;
    unsigned argument = lookup ? parameters[0] | parameters[1] << 8 : 0;
    SX7FrcxSlot *slot = frcx_slot(f, command, argument, true);
    if (frcx_writes_flash(command) &&
        !(command == FRCX_PLATFORM && slot && slot->count && size && slot->kept[0] == parameters[0])) {
        f->flash_writes += f->flash_writes < UINT16_MAX;
    }
    if (slot) {
        slot->count++;
        slot->size = size;
        memset(slot->kept, 0, FRCX_KEPT);
        memcpy(slot->kept, parameters, size < FRCX_KEPT ? size : FRCX_KEPT);
    } else {
        f->untracked++;
    }
    uint8_t data[FRCX_REPLY] = {0};
    unsigned bytes = frcx_reply_size(command);
    if (command == FRCX_BOOT_STATUS) {
        data[0] = FRCX_BOOT_OVER; /* before that nothing is answered */
    } else if (command == FRCX_DISPLAY && size == 1 && parameters[0] <= 1) {
        /* FrcOnOffDisplay controls the whole display, downstream of the
         * video and OSD mixer. Retain both planes while the light is off.
         * The converter also closes the video cover, in black, and opens
         * it again, whatever color it had before. */
        f->screen_off = !parameters[0];
        f->blank_argb = f->screen_off ? 0xff000000u : 0;
        f->blank_requests++;
    } else if (command == FRCX_POWER_OFF && size == 1 && parameters[0]) {
        /* The light, then the picture line, then the panel's own power.
         * Only a new start of the converter brings that back. The TV takes
         * about half a second for it, which is not modeled. */
        f->screen_off = f->panel_off = true;
        f->blank_argb = 0xff000000u;
        f->blank_requests++;
    } else if (command == FRCX_LANES && size >= 1) {
        f->unmeasured |= f->lanes && f->lanes != parameters[0];
        f->lanes = parameters[0];
    } else if (command == FRCX_MEASURE_LANES && size >= 2) {
        if (parameters[0] == 5 && (parameters[1] & 0x7f) == f->lanes) {
            f->unmeasured = false;
        }
    } else if (command == FRCX_LAMPS && size == 1) {
        f->lamps = parameters[0];
    } else if (command == FRCX_LOW_LATENCY && size == 1) {
        /* With other panels the converter's program also looks at the
         * rate and the motion level, but not with this TV's. */
        f->low_latency = parameters[0];
    } else if (command == FRCX_DISPLAY_STATUS && !size) {
        data[0] = !f->screen_off;
    } else if (command == FRCX_HDMI5_VOLTAGE) {
        data[0] = f->cable_power;
    } else if (command == FRCX_HDMI_ON && !size) {
        /* Wake the receiver, meant for a hidden HDMI 5, so that the device
         * there reads a new EDID. The timer does not ask what is shown. */
        f->hdmi_on = true;
        f->wake_until = now + FRCX_WAKE_NS;
        f->drive_at = f->drive_at ? now + FRCX_UNPLUG_NS + SX7A_PLUG_NS : 0;
    } else if (command == FRCX_PLL) {
        data[0] = !!f->hdmi.stable;
    } else if (command == FRCX_HDMI_STATUS && !size && f->hdmi.stable) {
        /* HDMI rather than DVI, a constant, then two little-endian 32-bit
         * fields. */
        data[0] = !f->dvi;
        data[1] = 1;
        data[2] = (uint8_t)(f->hdmi_status >> 20);
        data[6] = (f->hdmi_status >> 28) & 7;
        f->status_left = 4 + bytes;
    } else if (command == FRCX_INPUT && size == 1 && !parameters[0]) {
        /* The source that 0x050e chose, whatever is plugged in at HDMI 5. */
        if (f->route == 6) {
            frcx_timing(data, f->hdmi.stable, f->hdmi.requested);
            f->timing_left = f->hdmi.stable ? 4 + bytes : 0;
        } else {
            frcx_main_timing(data, f->route == 5 && f->bus && !frcx_unlocked(f) ? sx7a_panel_signal(f->bus)
                                                                                : (SX7PanelSignal){0});
        }
    } else if (command == FRCX_LATENCY) {
        unsigned rate = f->route == 6 ? f->hdmi.stable ? frcx_rate(f->hdmi.stable) : 0
                      : f->bus ? sx7a_panel_signal(f->bus).rate : 0;
        data[0] = frcx_latency(rate ? rate : 60, f->low_latency);
    } else if (command == FRCX_SET_EDID) {
        /* A table with a wrong checksum, or the present one, changes nothing. */
        if (sx7a_edid_sums(parameters + 4) && memcmp(f->edid, parameters, sizeof(f->edid))) {
            f->drive_at = 0;
            memcpy(f->edid, parameters, sizeof(f->edid));
            sx7a_edid(&f->caps, f->edid + 4);
        }
    } else if (command == FRCX_GET_EDID) {
        memcpy(data, f->edid, sizeof(f->edid));
    } else if (command == BACKLIGHT_READ && f->backlight.tables) {
        backlight_table(&f->backlight, data);
    } else if (command == FRCX_CHECKSUM_SET && size == sizeof(f->checksum)) {
        memcpy(f->checksum, parameters, size);
    } else if (command == FRCX_CHECKSUM) {
        memcpy(data, f->checksum, sizeof(f->checksum));
    } else if (command == FRCX_SAVE) {
        frcx_save(f);
    } else if (command == FRCX_CALLBACK_MASK && size == 4) {
        f->announced = parameters[0]; /* low byte of a little-endian word */
    } else if (command == FRCX_CALLBACKS) {
        for (unsigned i = 0; i < f->pending; ++i) {
            data[i] = f->tags[i];
            data[8 + 4 * i] = f->values[i];
            f->delivered += f->tags[i] == FRCX_HOTPLUG;
        }
        f->pending = 0;
    } else if (command == FRCX_WATCHDOG) {
        /* The converter's program counts these questions since its start,
         * in one byte. A smaller number than before means a new start. */
        data[0] = ++f->polls;
        f->watchdog_queries++;
    } else if (lookup) {
        /* The named command's number, then the parameters it last carried.
         * Nothing follows the number for a command not yet received, except
         * that the converter knows its panel. A TV answered 27 there. */
        const SX7FrcxSlot *last = frcx_slot(f, argument, 0, false);
        data[0] = parameters[0];
        data[1] = parameters[1];
        bytes = 2;
        if (last) {
            unsigned kept = last->size < FRCX_KEPT ? last->size : FRCX_KEPT;
            memcpy(data + 2, last->kept, kept);
            bytes += kept;
        } else if (argument == FRCX_PANEL_TYPE) {
            data[2] = FRCX_PANEL_NUMBER;
            bytes++;
        }
    } else if (bytes && !(command == FRCX_HDMI_STATUS && !size)) {
        /* A disconnected receiver has a modeled no-signal reply. Keep it
         * separate from a reply with a known size and no data model. */
        f->placeholders++;
    }
    if (bytes) {
        frcx_answer(f, m[1], data, bytes);
    }
    f->status = FRCX_READY;
}

/* Publish a fixed palette rather than arbitrary command parameters.
 * Bits 31:8 count accepted requests. 0 means no request, 7 means other. */
static uint32_t frcx_blank_state(const SX7Frcx *f)
{
    static const uint32_t palette[] = {
        0x00000000u, 0xff000000u, 0xffffffffu, 0xffff0000u, 0xff00ff00u, 0xff0000ffu
    };
    if (!f->blank_requests) {
        return 0;
    }
    unsigned index = 0;
    while (index < sizeof(palette) / sizeof(palette[0]) && palette[index] != f->blank_argb) {
        index++;
    }
    return (f->blank_requests << 8) | (index + 1);
}

static uint32_t frcx_line(const SX7Frcx *f)
{
    return (f->lanes & 0x7f) | (f->unmeasured ? FRCX_UNMEASURED : 0) | frcx_lanes_needed(f) << 8 |
           (uint32_t)f->flash_writes << 16;
}

/* Refresh the host-only counters. sx7_put comes from the including board. */
static void frcx_report(const SX7Frcx *f, uint8_t *page)
{
    const uint32_t totals[] = {f->frames, f->echoes, f->malformed, f->status_reads,
                               f->reply_bytes, f->rejected, f->untracked, frcx_blank_state(f)};
    for (unsigned i = 0; i < sizeof(totals) / sizeof(totals[0]); i++) {
        sx7_put(page, FRCX_COUNT + 4 * i, 4, totals[i]);
    }
    bool off = f->screen_off || f->panel_off || f->held;
    sx7_put(page, FRCX_SCREEN, 4, off ? FRCX_SCREEN_OFF : frcx_unlocked(f) ? FRCX_MAIN_LOST : 0);
    sx7_put(page, FRCX_LINE, 4, frcx_line(f));
    sx7_put(page, FRCX_FACTOR, 4, f->osd_factor);
    sx7_put(page, FRCX_PANEL, 4, f->panel_off | f->held << 1 | f->lamps << 8 | (uint32_t)f->releases << 16);
    const uint32_t activity[] = {FRCX_ACTIVITY_V1, f->main_requests, f->hdmi5_requests,
                                 f->watchdog_queries, f->placeholders, f->timing_reads,
                                 f->signal_reads};
    for (unsigned i = 0; i < sizeof(activity) / sizeof(activity[0]); i++) {
        sx7_put(page, FRCX_ACTIVITY + 4 * i, 4, activity[i]);
    }
    /* A command increments exactly one of these counts. Publish it once,
     * with matching sequence words around the state and both ARM times. */
    uint32_t seq = f->osd_on + f->osd_off + f->osd_sources + f->osd_blanks;
    if (sx7_get(page, FRCX_OSD, 4) != seq) {
        const uint32_t osd[] = {FRCX_OSD_V1, f->osd_plane, f->osd_on, f->osd_off,
                                f->osd_on_ms, f->osd_off_ms, f->osd_source,
                                f->osd_sources, f->osd_blanks};
        sx7_put(page, FRCX_OSD, 4, seq);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        for (unsigned i = 0; i < sizeof(osd) / sizeof(osd[0]); i++) {
            sx7_put(page, FRCX_OSD + 4 + 4 * i, 4, osd[i]);
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        sx7_put(page, FRCX_OSD + 4 + sizeof(osd), 4, seq);
    }
    backlight_report(&f->backlight, page, FRCX_BACKLIGHT);
    picture_report(&f->settings, page, FRCX_PICTURE);
    sx7_put(page, FRCX_NAMED, 4, frcx_colors(f));
    for (unsigned i = 0; i < FRCX_SLOTS && f->slots[i].count; i++) {
        uint32_t record = FRCX_COUNT + 32 + FRCX_RECORD * i;
        sx7_put(page, record, 2, f->slots[i].command);
        sx7_put(page, record + 2, 2, f->slots[i].argument);
        sx7_put(page, record + 4, 2, f->slots[i].size);
        sx7_put(page, record + 8, 4, f->slots[i].count);
    }
}

static uint8_t frcx_byte(SX7Frcx *f)
{
    if (f->sub == FRCX_SUB_STATUS) {
        /* Reading clears it, as on a TV. */
        uint8_t status = f->status;
        f->status = 0;
        f->status_reads++;
        return status;
    }
    if (f->sub == FRCX_SUB_REPLY && f->position < f->size) {
        f->reply_bytes++;
        return f->reply[f->position++];
    }
    return f->sub == FRCX_SUB_REPLY ? 0 : 0xff;
}

static void frcx_restart(SX7Frcx *f)
{
    f->count = f->remaining = f->first = 0;
    f->overrun = false;
}

/* The master abandoned the transfer or selected another address. */
static void frcx_release(SX7Frcx *f)
{
    frcx_restart(f);
    f->active = f->addressed = f->oversized = false;
    f->length = 0;
    f->command = 0;
}

static void frcx_push(SX7Frcx *f, uint8_t byte)
{
    if (f->count < FRCX_FIFO) {
        f->tx[f->count++] = byte;
    } else {
        f->overrun = true;
    }
}

static uint8_t frcx_pop(SX7Frcx *f)
{
    if (!f->remaining || f->first >= FRCX_FIFO) {
        return 0xff;
    }
    /* Advance only on actual FIFO reads. A skipped byte or changed lock
     * invalidates the observation, even if the reply was already queued. */
    bool timing = f->timing_left != 0;
    unsigned *left = timing ? &f->timing_left : &f->status_left;
    if (f->sub == FRCX_SUB_REPLY && *left) {
        unsigned byte = f->position - f->remaining, next = f->size - *left;
        if (byte > next) {
            *left = 0;
        } else if (byte == next && !--*left) {
            if (timing) {
                f->sampled = f->hdmi.stable;
                f->timing_reads++;
            } else {
                f->hdmi_status |= FRCX_STATUS_READ;
                f->signal_reads++;
            }
        }
    }
    --f->remaining;
    return f->rx[f->first++];
}

/* Carry out what arrived during the start. True if there was something. */
static bool frcx_catch_up(SX7Frcx *f, int64_t now)
{
    if (!f->waiting || now < f->ready_at || f->active) {
        return false;
    }
    unsigned end = f->waiting;
    f->waiting = 0;
    for (unsigned at = 0; at < end; at += f->length) {
        const uint8_t *m = f->input + at;
        unsigned size = at + 6 <= end ? m[4] + (m[5] << 8) + 6u : end - at;
        f->length = size < end - at ? size : end - at;
        memcpy(f->frame, m, f->length);
        frcx_execute(f, now);
    }
    f->length = 0;
    return true;
}

static bool frcx_reading(const SX7Frcx *f)
{
    return f->active && f->reading;
}

/* START opens a message in the direction of the address byte, also as a
 * repeated start. NEXT moves another FIFO of the same message. STOP ends
 * it, and only then does a written command frame take effect. */
static bool frcx_transfer(SX7Frcx *f, int64_t now)
{
    if (f->overrun || (f->wire >> 1) != FRCX_ADDRESS) {
        return false;
    }
    if (f->command == FRCX_STOP) {
        if (!f->active) {
            return false;
        }
        if (!f->reading && f->addressed && f->sub == FRCX_SUB_COMMAND) {
            frcx_execute(f, now);
        }
        f->active = f->addressed = f->oversized = false;
        f->length = 0;
        return true;
    }
    bool read = (f->wire & 1u) != 0;
    if (f->command == FRCX_START) {
        f->reading = read;
        if (!read) {
            f->addressed = f->oversized = false;
            f->length = 0;
        }
    } else if (f->command != FRCX_NEXT || !f->active || read != f->reading) {
        return false;
    }
    if (read) {
        if (f->count || f->receive > FRCX_FIFO) {
            return false;
        }
        for (unsigned i = 0; i < f->receive; i++) {
            f->rx[i] = frcx_byte(f);
        }
        f->first = 0;
        f->remaining = f->receive;
    } else {
        for (unsigned i = 0; i < f->count; i++) {
            if (!f->addressed) {
                f->sub = f->tx[i];
                f->addressed = true;
            } else if (f->length < FRCX_FRAME) {
                f->frame[f->length++] = f->tx[i];
            } else {
                f->oversized = true;
            }
        }
    }
    f->active = true;
    return true;
}

static bool frcx_finish(SX7Frcx *f, int64_t now)
{
    bool success = f->command && !f->held && frcx_transfer(f, now);
    f->count = f->command = 0;
    f->overrun = false;
    if (!success) {
        f->active = f->addressed = f->oversized = false;
        f->length = 0;
        f->remaining = 0;
        f->rejected += !f->held;
    }
    return success;
}

#endif
