/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Compressed sound from HDMI: AC-3 and E-AC-3 in IEC 61937 bursts.
 *
 * The audio processor hands such bursts on unchanged. One way leads to
 * S/PDIF input 2 of the AV core, whose stream 1 writes them to a ring in
 * memory, where the stock firmware finds and decodes the frames. The other
 * leads to the optical socket, through transmitters 4, 7 and 11 in
 * hardware/lumo-spdif.h.
 *
 * The input looks for a burst's preamble. When it finds the first one it
 * latches the type and length and interrupts, and it interrupts again when
 * the sound ends. The firmware then writes the distance between bursts to
 * the low byte of the format word. The model needs no such hint.
 *
 * The bursts repeat the test tone in hardware/lumo-bursts.h. E-AC-3 runs at
 * four times the sample rate, so its frames are four times as far apart.
 *
 * SX7Coded is part of SX7AudioIn (hardware/lumo-audio-in.h), which holds the
 * lock, calls cod_tick with the time gone by and publishes the format byte.
 *
 * Registers and their use come from the stock AV firmware, the bursts from
 * IEC 61937. Its decoder skips at most 24576 bytes to the next E-AC-3 frame,
 * which is one period at four bytes per frame, so the ring holds 16-bit
 * words without gaps. Assumptions: their byte order, which the decoder
 * detects, and that all three transmitters send what the selected input
 * receives. Not modeled: DTS, which the TV's EDID does not offer, bits 9
 * and 10 of the format word and compressed data on input 1, which the
 * firmware uses for PCM only. */
#ifndef LUMO_CODED_H
#define LUMO_CODED_H

#include "lumo-audio.h"
#include "lumo-bursts.h"

enum { COD_AC3 = 1, COD_EAC3 = 21 };  /* burst types */
#define COD_CONTROL 0x11002044u       /* AUD_RUN */
#define COD_FORMAT  0x11002048u
#define COD_PACKED  0x00008000u       /* take compressed data only */
#define COD_SYNC    0x1100204cu       /* 1 while bursts arrive, read only */
#define COD_BURST   0x11002050u       /* Pc and Pd of the first, read only */
#define COD_SYNCED  0x00000001u       /* in AUD_OUTPUT: COD_SYNC changed */
#define COD_STREAM  (AUD_BRIDGE + 0x140u) /* stream 1 of the capture side */
#define COD_WRITE   0x18u             /* write pointer, 16-byte units, read only */
#define COD_FILLED  0x20u             /* in AUD_BRIDGE_ST: LENGTH more bytes */

typedef struct {
    uint8_t type;      /* of the bursts that arrive, or 0 */
    bool synced;       /* the input has found one */
    bool deaf;         /* the input listens to another line. Set by the owner */
    uint64_t phase;    /* progress towards the next frame, below 10^9 */
    uint32_t frame;    /* place in the loop of bursts */
    uint32_t position; /* bytes written since the start of the ring */
    uint32_t since;    /* bytes written since the last bridge interrupt */
} SX7Coded;

static inline uint32_t cod_rate(unsigned type)
{
    return type == COD_EAC3 ? 192000 : 48000;
}

/* Frames from one burst to the next. */
static inline uint32_t cod_period(unsigned type)
{
    return type == COD_EAC3 ? 6144 : 1536;
}

/* Pc and Pd. The length counts bytes for E-AC-3 and bits for AC-3. */
static inline uint32_t cod_burst(unsigned type)
{
    return type | (type == COD_EAC3 ? COD_BYTES : 8 * COD_BYTES) << 16;
}

/* One of the two 16-bit words in a frame of the loop. */
static inline uint16_t cod_word(unsigned type, uint32_t frame, unsigned k)
{
    uint32_t burst = frame / cod_period(type), word = 2 * (frame % cod_period(type)) + k;
    if (word < 4) {
        return word < 2 ? (word ? 0x4e1f : 0xf872) : cod_burst(type) >> 16 * (word - 2);
    }
    uint32_t at = 2 * (word - 4);
    if (at >= COD_BYTES) {
        return 0;
    }
    const uint8_t *data = (type == COD_EAC3 ? cod_eac3 : cod_ac3) + burst * COD_BYTES + at;
    return data[0] << 8 | data[1];
}

static inline bool cod_running(uint8_t *bus)
{
    return (sx7_get(bus, COD_CONTROL, 4) & AUD_RUN) && (sx7_get(bus, COD_FORMAT, 4) & COD_PACKED) &&
           aud_ring(bus, COD_STREAM) && (sx7_get(bus, COD_STREAM + AUD_CONFIG, 4) >> 8 & 7) == 4;
}

static inline void cod_publish(const SX7Coded *c, uint8_t *bus)
{
    uint32_t start = sx7_get(bus, COD_STREAM + AUD_START, 4) & 0xffffff;
    sx7_put(bus, COD_STREAM + COD_WRITE, 4, start + (c->position >> 4));
    sx7_put(bus, COD_SYNC, 4, c->synced);
    sx7_put(bus, COD_BURST, 4, c->synced ? cod_burst(c->type) : 0);
}

/* Pass on every frame of the last `gone` nanoseconds, at most a second.
 * type is what the selected HDMI input receives, or 0. */
static inline void cod_tick(SX7Coded *c, uint8_t *ram, SX7AudioOut *out, uint8_t *bus, unsigned type, uint64_t gone)
{
    bool running = cod_running(bus) && !c->deaf;
    if (c->synced && (!running || type != c->type)) {
        out->output |= running ? COD_SYNCED : 0; /* a stopped input reports nothing */
        c->synced = false;
    }
    if (type != c->type) {
        c->type = type;
        c->phase = c->frame = 0;
        spd_link(&out->optical, type ? cod_rate(type) : 0, type ? cod_burst(type) : 0);
    }
    if (type) {
        uint32_t ring = aud_ring(bus, COD_STREAM), start = (sx7_get(bus, COD_STREAM + AUD_START, 4) & 0xffffff) << 4;
        uint32_t length = (sx7_get(bus, COD_STREAM + AUD_LENGTH, 4) & 0xffffff) << 4;
        c->phase += gone * cod_rate(type);
        uint32_t frames = c->phase / 1000000000;
        c->phase %= 1000000000;
        for (uint32_t i = 0; i < frames; ++i) {
            uint16_t left = cod_word(type, c->frame, 0), right = cod_word(type, c->frame, 1);
            if (running) {
                uint8_t bytes[] = {left, left >> 8, right, right >> 8};
                memcpy(ram + start + c->position, bytes, 4);
                c->position = (c->position + 4) % ring;
                if (!c->synced && c->frame % cod_period(type) == 1) {
                    c->synced = true;
                    out->output |= COD_SYNCED;
                }
            }
            spd_pass(&out->optical, bus, left, right);
            c->frame = (c->frame + 1) % (COD_FRAMES * cod_period(type));
        }
        if (running) {
            out->bridge |= length && c->since + 4 * frames >= length ? COD_FILLED : 0;
            c->since = length ? (c->since + 4 * frames) % length : 0;
        }
    }
    cod_publish(c, bus);
}

/* Nanoseconds from the last cod_tick to the next bridge interrupt, or 0. */
static inline int64_t cod_wait(const SX7Coded *c, uint8_t *bus)
{
    uint32_t length = (sx7_get(bus, COD_STREAM + AUD_LENGTH, 4) & 0xffffff) << 4;
    if (!c->type || c->deaf || !cod_running(bus) || length <= c->since) {
        return 0;
    }
    uint64_t frames = (length - c->since + 3) / 4, rate = cod_rate(c->type);
    return (frames * 1000000000 - c->phase + rate - 1) / rate;
}

/* Apply a 32-bit store after the caller has caught up and written the bus
 * page. The write pointer and the burst's words are read only. */
static inline void cod_write(SX7Coded *c, uint8_t *bus, uint32_t reg, uint32_t value)
{
    if (reg == COD_STREAM + AUD_FLUSH && (value & 1)) {
        c->position = c->since = 0;
    }
    if (reg == COD_SYNC || reg == COD_BURST || reg - COD_STREAM < 0x40) {
        cod_publish(c, bus);
    }
}

#endif
