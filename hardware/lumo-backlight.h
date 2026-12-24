/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Overall brightness of the M60-D1's LED backlight, as the panel converter
 * would set it from the commands of the stock software. lumo-frcx.h passes
 * each accepted command frame here and publishes the result in the host
 * page. sim/backlight.py reads it. Nothing goes back to the guest except
 * the settings table, which it can read again.
 *
 * The converter's program is not run. Its duty calculation was read from
 * the program and is repeated here: a 12-bit duty, either from the Backlight
 * level or, with Auto Brightness, from the light sensor. The limits and
 * curves are not in this file. The guest sends them for its panel in the
 * settings table. Two things are choices of the model:
 *  - BACKLIGHT_LOW and BACKLIGHT_SPAN apply until the guest has sent a
 *    table. The program has the same numbers for a table that is wrong.
 *  - Until a first sensor reading arrives, the level decides.
 *
 * The converter approaches a new sensor value in small steps and raises
 * the LED current for some HDR scenes. Here a change is immediate and the
 * extra current is absent. The main chip sends no data for single LED
 * zones, only a switch, which is kept here. sim/dimming.py works the zones
 * out from the picture that the viewer draws. */
#ifndef LUMO_BACKLIGHT_H
#define LUMO_BACKLIGHT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Converter commands and their parameters */
#define BACKLIGHT_CURRENT 0x0319u /* LED current with and without Clear Action, 3 bytes each */
#define BACKLIGHT_HDR 0x031fu     /* 1 byte, 0 for SDR */
#define BACKLIGHT_LEVEL 0x0600u   /* 1 byte, 0 to 100 */
#define BACKLIGHT_SENSOR 0x060du  /* 1 byte, 0 off, else the curve 1 to 3 */
#define BACKLIGHT_VALUE 0x060eu   /* 16-bit light sensor reading */
#define BACKLIGHT_ZONES 0x060fu   /* 1 byte, 0 off. 3 and 4 also select HDR */
#define BACKLIGHT_CLEAR 0x0610u   /* 1 byte, 1 for Clear Action */
#define BACKLIGHT_READ 0x0611u    /* the table back */
#define BACKLIGHT_TABLE 0x0612u   /* 52 little-endian 16-bit words */

/* Word indices in the table */
#define BACKLIGHT_WORDS 52u
#define BACKLIGHT_MIN 0u       /* duty at level 0, then at 100 */
#define BACKLIGHT_CLEAR_MIN 2u /* the same with Clear Action */
#define BACKLIGHT_CURVES 4u    /* per sensor mode 5 duties, then their 5 readings */
#define BACKLIGHT_READINGS 34u /* first and last reading of the straight curves */
#define BACKLIGHT_OFFSETS 36u  /* per sensor mode, added to BACKLIGHT_MIN */
#define BACKLIGHT_TOPS 39u     /* per sensor mode, duty at the last reading */
#define BACKLIGHT_FLAGS 46u    /* low 2 bits: 1 selects the 5-point curves */

#define BACKLIGHT_FULL 0xfffu
#define BACKLIGHT_LOW 0x267u
#define BACKLIGHT_SPAN 0xd98u

/* Host page record: a change count, the layout, eight words, the count
 * again. BACKLIGHT_SEEN marks a setting that the guest has sent. */
#define BACKLIGHT_V1 0x314c4b42u
#define BACKLIGHT_SEEN 0x80000000u
#define BACKLIGHT_REPORT 11u

typedef struct {
    uint16_t table[BACKLIGHT_WORDS];
    uint32_t level, sensor, value, zones, clear; /* BACKLIGHT_SEEN and the value */
    uint8_t current[6];
    bool hdr, by_sensor;
    uint32_t tables, changes;
    uint32_t duty;  /* 0 to BACKLIGHT_FULL */
    uint32_t light; /* light output in 1/65536 of the maximum. 0 before the first level */
} SX7Backlight;

static unsigned backlight_line(const SX7Backlight *b, unsigned low, unsigned high,
                               unsigned first, unsigned last, unsigned at)
{
    if (low >= high || first >= last || high > BACKLIGHT_FULL) {
        return BACKLIGHT_LOW + (b->level & 255) * BACKLIGHT_SPAN / 100;
    }
    at = at < first ? first : at > last ? last : at;
    return low + (high - low) * (at - first) / (last - first);
}

static unsigned backlight_curve(const uint16_t *duty, unsigned at)
{
    const uint16_t *reading = duty + 5;
    if (at <= reading[0] || reading[0] >= reading[4]) {
        return duty[0];
    }
    for (unsigned i = 1; i < 5; i++) {
        if (at <= reading[i] && reading[i] > reading[i - 1]) {
            int rise = duty[i] - duty[i - 1];
            return duty[i - 1] + rise * (int)(at - reading[i - 1]) / (reading[i] - reading[i - 1]);
        }
    }
    return duty[4];
}

/* LED current in the converter's own units. Only the ratio is used. */
static unsigned backlight_current(const uint8_t *p)
{
    unsigned dac = p[1] | p[2] << 8;
    return ((dac >> 6) + (dac & 3)) * (p[0] & 4 ? 8 : 5);
}

/* The converter then ignores the sensor and Clear Action. */
static bool backlight_hdr(const SX7Backlight *b)
{
    return b->hdr || (b->zones & 255) >= 3;
}

static void backlight_update(SX7Backlight *b)
{
    const uint16_t *t = b->table;
    bool hdr = backlight_hdr(b);
    bool clear = !hdr && (b->clear & 255) == 1;
    unsigned mode = hdr ? 0 : b->sensor & 255, value = b->value & 0xffff;
    unsigned duty, normal = backlight_current(b->current + 3);

    b->by_sensor = mode && b->value && b->tables;
    if (!b->by_sensor) {
        const uint16_t *limits = t + (clear ? BACKLIGHT_CLEAR_MIN : BACKLIGHT_MIN);
        duty = backlight_line(b, limits[0], limits[1], 0, 100, b->level & 255);
    } else {
        if (mode > 3) {
            duty = BACKLIGHT_FULL;
        } else if ((t[BACKLIGHT_FLAGS] & 3) == 1) {
            duty = backlight_curve(t + BACKLIGHT_CURVES + 10 * (mode - 1), value);
        } else {
            duty = backlight_line(b, t[BACKLIGHT_MIN] + t[BACKLIGHT_OFFSETS + mode - 1],
                                  t[BACKLIGHT_TOPS + mode - 1], t[BACKLIGHT_READINGS],
                                  t[BACKLIGHT_READINGS + 1], value);
        }
        if (clear) {
            duty = duty * t[BACKLIGHT_CLEAR_MIN + 1] / BACKLIGHT_FULL;
        }
    }
    b->duty = duty < BACKLIGHT_FULL ? duty : BACKLIGHT_FULL;
    uint64_t light = b->level ? ((uint64_t)b->duty << 16) / BACKLIGHT_FULL : 0;
    if (clear && normal && backlight_current(b->current) > normal) {
        light = light * backlight_current(b->current) / normal;
    }
    b->light = light < 65536 ? light : 65536;
}

/* Take one accepted command frame. Other commands and sizes change nothing. */
static void backlight_command(SX7Backlight *b, unsigned command, const uint8_t *p, unsigned size)
{
    uint32_t byte = BACKLIGHT_SEEN | (size ? p[0] : 0);
    if (command == BACKLIGHT_LEVEL && size == 1) {
        b->level = p[0] < 100 ? byte : BACKLIGHT_SEEN | 100;
    } else if (command == BACKLIGHT_SENSOR && size == 1) {
        b->sensor = byte;
    } else if (command == BACKLIGHT_VALUE && size == 2) {
        b->value = byte | (uint32_t)p[1] << 8;
    } else if (command == BACKLIGHT_ZONES && size == 1 && p[0] < 5) {
        /* 14 and 15 bracket a group of changes. The converter ignores the
         * picture mode numbers that share this command. */
        b->zones = byte;
    } else if (command == BACKLIGHT_CLEAR && size == 1) {
        b->clear = byte;
    } else if (command == BACKLIGHT_HDR && size == 1) {
        b->hdr = p[0] != 0;
    } else if (command == BACKLIGHT_CURRENT && size == sizeof(b->current)) {
        memcpy(b->current, p, size);
    } else if (command == BACKLIGHT_TABLE && size == 2 * BACKLIGHT_WORDS) {
        for (unsigned i = 0; i < BACKLIGHT_WORDS; i++) {
            b->table[i] = p[2 * i] | p[2 * i + 1] << 8;
        }
        b->tables++;
    } else {
        return;
    }
    b->changes++;
    backlight_update(b);
}

static void backlight_table(const SX7Backlight *b, uint8_t *data)
{
    for (unsigned i = 0; i < BACKLIGHT_WORDS; i++) {
        data[2 * i] = b->table[i];
        data[2 * i + 1] = b->table[i] >> 8;
    }
}

/* Publish once per change. sx7_get and sx7_put come from the including board. */
static void backlight_report(const SX7Backlight *b, uint8_t *page, uint32_t at)
{
    const uint32_t words[BACKLIGHT_REPORT] = {
        b->changes, BACKLIGHT_V1, b->level, b->sensor, b->value, b->zones, b->clear,
        (uint32_t)backlight_hdr(b) | (uint32_t)b->by_sensor << 1 | (uint32_t)(b->tables != 0) << 2,
        b->duty, b->light, b->changes,
    };
    if (sx7_get(page, at, 4) == b->changes) {
        return;
    }
    sx7_put(page, at, 4, words[0]);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (unsigned i = 1; i < BACKLIGHT_REPORT - 1; i++) {
        sx7_put(page, at + 4 * i, 4, words[i]);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sx7_put(page, at + 4 * (BACKLIGHT_REPORT - 1), 4, words[BACKLIGHT_REPORT - 1]);
}

#endif
