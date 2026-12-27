/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The four HiDTV I2C masters: control, address, FIFO data, status and
 * receive count registers, a nominal 100 kHz clock and one interrupt each.
 * Both graphics variants have a board-specific amplifier (lumo-amp.h).
 * The SX7A 488 adds a frame-rate converter (lumo-frcx.h), the HDMI 1
 * retimer (lumo-retimer.h) and an optional ambient light sensor
 * (lumo-light.h) on the same master. Each device decides whether a command
 * is acknowledged. No host bus is exposed. Unattached addresses receive a
 * NACK. The converter's event pulse leaves the bus: i2c_tick() hands it to
 * gpio_pulse() (lumo-gpio.h), which the including file supplies.
 *
 * Ports are numbered by register block from 0xf502b000. The stock driver
 * registers them in another order: ports 0 to 3 are its i2c-3, i2c-0,
 * i2c-1 and i2c-2. */
#ifndef LUMO_SX7_I2C_H
#define LUMO_SX7_I2C_H

#define I2C_BASE 0xf502b080u
#define I2C_PORTS 4
#define I2C_GO 2u
#define I2C_ENABLE 1u
#define I2C_DONE 1u
#define I2C_ENDED 2u
#define I2C_NACK 4u

#ifdef LUMO_SX7B_DRAW
#include "lumo-amp-report.h"
#endif

#ifdef LUMO_SX7A_488
#include "lumo-clock.h"
#include "lumo-cadence.h"
#include "lumo-video.h"

/* Mirror only derived capabilities into the display processor's host
 * page. A C52 EDID rewrite must never lend a source half an old table. */
static inline void sx7a_ddc_mirror(uint8_t *video, uint32_t lines, const SX7DdcReport *reports)
{
    for (unsigned i = 0; i < 4; ++i) {
        const SX7DdcReport *r = reports + i;
        uint32_t stereo = 0;
        if (lines & (256u << i)) {
            uint32_t tag = __atomic_load_n(&r->end, __ATOMIC_ACQUIRE);
            uint32_t mask = sx7a_offered(__atomic_load_n(&r->caps.stereo, __ATOMIC_RELAXED),
                                         __atomic_load_n(&r->caps.channels, __ATOMIC_RELAXED));
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (tag && tag == __atomic_load_n(&r->begin, __ATOMIC_RELAXED)) {
                stereo = mask;
            }
        }
        if (sx7_get(video, SX7A_RX_STEREO(i), 4) != stereo) {
            sx7_put(video, SX7A_RX_STEREO(i), 4, stereo);
        }
    }
    sx7_put(video, SX7A_DDC_LINES, 4, lines);
}

/* One host-only page of saturating counters. Each master has one
 * counter per wire address (seven address bits and the direction).
 * Record only START requests with no virtual device on that master.
 * No FIFO bytes are copied, and probing never adds an endpoint. */
#define I2C_MISSING 0x7000u
#define I2C_MISSING_END (I2C_MISSING + I2C_PORTS * 256u * 4u)
static void i2c_unattached(SX7 *s, unsigned index, uint8_t wire)
{
    uint32_t at = I2C_MISSING + (index * 256u + wire) * 4u;
    uint32_t count = sx7_get(s->video, at, 4);
    if (count != UINT32_MAX) {
        sx7_put(s->video, at, 4, count + 1);
    }
}
#endif

static void i2c_status(SX7 *s, unsigned index, uint8_t flags)
{
    static const uint8_t irq[I2C_PORTS] = {117, 82, 83, 84};
    uint32_t port = I2C_BASE + (index << 12);
    sx7_put(s->registers, port + 12, 1, flags);
    qemu_set_irq(s->irq[irq[index] - 32], !!(flags & (I2C_DONE | I2C_ENDED)));
}

static void i2c_tick(SX7 *s, int64_t now)
{
#ifdef LUMO_SX7A_488
    TAS5707 *tas = &s->amp.tas;
    if (tas->trim_at && now >= tas->trim_at) {
        tas5707_tick(tas, now);
        sx7_put(s->video, TAS_CONTROL, 4, tas5707_control(tas));
    }
    if (frcx_catch_up(&s->frcx, now)) {
        frcx_report(&s->frcx, s->video);
    }
    frcx_cable(&s->frcx, (sx7_get(s->video, SX7A_CABLES, 4) & SX7A_HDMI5_5V) != 0);
    uint32_t previous = s->frcx.hdmi.stable;
    bool dvi = sx7a_format(s->video, 4) == SX7A_FORMAT_DVI, same = dvi == s->frcx.dvi;
    s->frcx.dvi = dvi;
    /* Another format interrupts the signal. */
    frcx_input(&s->frcx, same ? sx7_get(s->video, SX7A_SOURCE(4), 4) : 0, now);
    if (s->frcx.hdmi.stable != previous) {
        sx7_put(s->video, SX7A_HDMI5_CLOCK, 4, s->frcx.hdmi.stable);
    }
    if (sx7_get(s->video, SX7A_HDMI5_READ, 4) != s->frcx.sampled) {
        sx7_put(s->video, SX7A_HDMI5_READ, 4, s->frcx.sampled);
    }
    bool edge = sx7a_edge(&s->frcx.hdmi, now);
    if (edge || s->frcx.hdmi.stable != previous) {
        sx7a_report_edges(s->video, SX7A_HDMI5_EDGES, &s->frcx.hdmi);
    }
    frcx_status_input(&s->frcx, sx7_get(s->video, SX7A_AUDIO_MODE(4), 4), edge);
    if (sx7_get(s->video, SX7A_HDMI5_STATUS, 4) != s->frcx.hdmi_status) {
        sx7_put(s->video, SX7A_HDMI5_STATUS, 4, s->frcx.hdmi_status);
    }
    if (s->frcx.interrupt) {
        s->frcx.interrupt = false;
        gpio_pulse(s, FRCX_PIN);
    }
    sx7a_video_tick(&s->frcx, s->video, s->registers);
    /* The main chip changes its color format without a command. */
    if (sx7_get(s->video, FRCX_NAMED, 4) != frcx_colors(&s->frcx)) {
        sx7_put(s->video, FRCX_NAMED, 4, frcx_colors(&s->frcx));
    }
    /* Neither does a change of its raster, which can need other lanes. */
    if (sx7_get(s->video, FRCX_LINE, 4) != frcx_line(&s->frcx)) {
        frcx_report(&s->frcx, s->video);
    }
#endif
    for (unsigned i = 0; i < I2C_PORTS; i++) {
        if (s->i2c_due[i] && now >= s->i2c_due[i]) {
            s->i2c_due[i] = 0;
#ifdef LUMO_SX7B_DRAW
            if (i == AMP_PORT && s->amp.command) {
                SX7Amp *a = &s->amp;
                uint8_t done = a->command == AMP_STOP ? I2C_ENDED : I2C_DONE;
                bool ok = amp_finish(a, now);
                amp_report(a, s->video);
                i2c_status(s, i, ok ? done : I2C_DONE | I2C_NACK);
                continue;
            }
#endif
#ifdef LUMO_SX7A_488
            if (i == LIGHT_PORT && s->light.command) {
                uint8_t done = s->light.command == LIGHT_STOP ? I2C_ENDED : I2C_DONE;
                bool ok = light_finish(&s->light, s->video);
                i2c_status(s, i, ok ? done : I2C_DONE | I2C_NACK);
                continue;
            }
            if (i == RETIMER_PORT && s->retimer.command) {
                uint8_t done = s->retimer.command == RETIMER_STOP ? I2C_ENDED : I2C_DONE;
                bool ok = retimer_finish(&s->retimer);
                i2c_status(s, i, ok ? done : I2C_DONE | I2C_NACK);
                continue;
            }
            if (i == FRCX_PORT && s->frcx.command) {
                uint8_t done = s->frcx.command == FRCX_STOP ? I2C_ENDED : I2C_DONE;
                bool ok = frcx_finish(&s->frcx, now);
                frcx_report(&s->frcx, s->video);
                sx7_put(s->video, SX7A_HDMI5_NOTE, 4, s->frcx.delivered);
                sx7_put(s->video, SX7A_HDMI5_DISPLAY, 4, s->frcx.caps.flags);
                if (s->frcx.caps.flags) {
                    sx7a_report_edid((SX7DdcReport *)(s->video + SX7A_FRC_CAPS), &s->frcx.caps);
                }
                i2c_status(s, i, ok ? done : I2C_DONE | I2C_NACK);
                continue;
            }
#endif
            i2c_status(s, i, I2C_DONE | I2C_NACK);
        }
    }
}

#ifdef LUMO_SX7A_488
/* The guest can poll status or issue a new transfer before QEMU has
 * dispatched the last completion. Finish it before the register access. */
static inline void sx7a_i2c_access(SX7 *s, uint32_t reg)
{
    unsigned off = reg - I2C_BASE;
    unsigned port = off >> 12;
    if (port < I2C_PORTS && (off & 4095) < 48 && s->i2c_due[port]) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        if (now >= s->i2c_due[port]) {
            i2c_tick(s, now);
        }
    }
}

static inline int64_t sx7a_i2c_deadline(const SX7 *s, int64_t now, int64_t wake)
{
    for (unsigned i = 0; i < I2C_PORTS; ++i) {
        wake = sx7a_earlier(now, wake, s->i2c_due[i]);
    }
    return sx7a_earlier(now, wake, sx7a_receiver_deadline(&s->frcx.hdmi));
}
#endif

/* Nine clocks at a nominal 100 kHz per address or data byte. */
static int64_t i2c_complete_at(unsigned bytes)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t duration = INT64_C(90000) * (1 + bytes);
#ifdef LUMO_SX7A_488
    return sx7a_after_ns(now, duration);
#else
    return now + duration;
#endif
}

static uint32_t i2c_write(SX7 *s, uint32_t reg, uint32_t value)
{
    uint32_t off = reg - I2C_BASE;
    unsigned index = off >> 12;
    if (index >= I2C_PORTS) {
        return value;
    }
#ifdef LUMO_SX7A_488
    if (index == LIGHT_PORT && (off & 4095) == 4) {
        if (s->light.command) {
            s->light.overrun = true;
        } else {
            light_release(&s->light);
        }
    } else if (index == LIGHT_PORT && (off & 4095) == 8 &&
               (sx7_get(s->registers, reg - 4, 1) >> 1) == LIGHT_ADDRESS &&
               light_present(sx7_get(s->video, LIGHT_INPUT, 4))) {
        light_push(&s->light, value);
    }
    if (index == RETIMER_PORT && (off & 4095) == 4) {
        if (s->retimer.command) {
            s->retimer.overrun = true;
        } else {
            retimer_release(&s->retimer);
        }
    } else if (index == RETIMER_PORT && (off & 4095) == 8 &&
               (sx7_get(s->registers, reg - 4, 1) >> 1) == RETIMER_ADDRESS) {
        retimer_push(&s->retimer, value);
    }
    if (index == FRCX_PORT && (off & 4095) == 4) {
        /* A new address byte empties the FIFO. Another device's address
         * also ends any converter message in progress. */
        if (s->frcx.command) {
            s->frcx.overrun = true;
        } else if ((value >> 1) == FRCX_ADDRESS) {
            frcx_restart(&s->frcx);
        } else {
            frcx_release(&s->frcx);
        }
    } else if (index == FRCX_PORT && (off & 4095) == 8 &&
               (sx7_get(s->registers, reg - 4, 1) >> 1) == FRCX_ADDRESS) {
        if (s->frcx.command) {
            s->frcx.overrun = true;
        } else {
            frcx_push(&s->frcx, value);
        }
    }
#endif
    switch (off & 4095) {
#ifdef LUMO_SX7B_DRAW
    case 4:
        if (index == AMP_PORT) {
            if (s->amp.command) {
                s->amp.overrun = true;
            } else {
                amp_restart(&s->amp);
                if ((value & 0xfe) != (AMP_ADDRESS << 1)) {
                    s->amp.active = false;
                }
            }
        }
        break;
    case 8:
        if (index == AMP_PORT && (sx7_get(s->registers, reg - 4, 1) >> 1) == AMP_ADDRESS) {
            if (s->amp.command) {
                s->amp.overrun = true;
            } else {
                amp_push(&s->amp, value);
            }
        }
        break;
#endif
    case 12:
        /* The guest reads the status and acknowledges its four low bits. */
        value = sx7_get(s->registers, reg, 1) & ~(value & 15);
        i2c_status(s, index, value);
        break;
    case 0:
        if (!(value & I2C_ENABLE)) {
#ifdef LUMO_SX7B_DRAW
            if (index == AMP_PORT) {
                amp_restart(&s->amp);
                s->amp.active = false;
                s->amp.command = 0;
                value &= ~AMP_COMMANDS;
            }
#endif
#ifdef LUMO_SX7A_488
            if (index == LIGHT_PORT) {
                light_release(&s->light);
                value &= ~LIGHT_COMMANDS;
            }
            if (index == RETIMER_PORT) {
                retimer_release(&s->retimer);
                value &= ~RETIMER_COMMANDS;
            }
            if (index == FRCX_PORT) {
                frcx_release(&s->frcx);
                value &= ~FRCX_COMMANDS;
            }
#endif
            s->i2c_due[index] = 0;
            i2c_status(s, index, 0);
#ifdef LUMO_SX7B_DRAW
        } else if (index == AMP_PORT && (value & AMP_COMMANDS) &&
                   (sx7_get(s->registers, reg + 4, 1) >> 1) == AMP_ADDRESS) {
            SX7Amp *a = &s->amp;
            if (s->i2c_due[index]) {
                a->overrun = true;
            } else {
                a->command = value & AMP_COMMANDS;
                a->address = sx7_get(s->registers, reg + 4, 1);
                a->receive = sx7_get(s->registers, reg + 44, 1);
                unsigned bytes = (a->address & 1) ? a->receive : a->count;
                if (a->command == AMP_STOP || bytes > AMP_FIFO) {
                    bytes = 0;
                }
                s->i2c_due[index] = i2c_complete_at(bytes);
            }
            value &= ~AMP_COMMANDS;
#endif
#ifdef LUMO_SX7A_488
        } else if (index == LIGHT_PORT && (value & LIGHT_COMMANDS) &&
                   (sx7_get(s->registers, reg + 4, 1) >> 1) == LIGHT_ADDRESS &&
                   light_present(sx7_get(s->video, LIGHT_INPUT, 4))) {
            SX7Light *l = &s->light;
            if (s->i2c_due[index]) {
                l->overrun = true;
            } else {
                l->command = value & LIGHT_COMMANDS;
                l->wire = sx7_get(s->registers, reg + 4, 1);
                l->receive = sx7_get(s->registers, reg + 44, 1);
                unsigned bytes = (l->wire & 1) ? l->receive : l->count;
                if (l->command == LIGHT_STOP || bytes > sizeof(l->tx)) {
                    bytes = 0;
                }
                s->i2c_due[index] = i2c_complete_at(bytes);
            }
            value &= ~LIGHT_COMMANDS;
        } else if (index == RETIMER_PORT && (value & RETIMER_COMMANDS) &&
                   (sx7_get(s->registers, reg + 4, 1) >> 1) == RETIMER_ADDRESS) {
            SX7Retimer *r = &s->retimer;
            if (s->i2c_due[index]) {
                r->overrun = true;
            } else {
                r->command = value & RETIMER_COMMANDS;
                r->wire = sx7_get(s->registers, reg + 4, 1);
                r->receive = sx7_get(s->registers, reg + 44, 1);
                unsigned bytes = (r->wire & 1) ? r->receive : r->count;
                if (r->command == RETIMER_STOP || bytes > sizeof(r->tx)) {
                    bytes = 0;
                }
                s->i2c_due[index] = i2c_complete_at(bytes);
            }
            value &= ~RETIMER_COMMANDS;
        } else if (index == FRCX_PORT && (value & FRCX_COMMANDS) &&
                   (sx7_get(s->registers, reg + 4, 1) >> 1) == FRCX_ADDRESS) {
            SX7Frcx *f = &s->frcx;
            if (s->i2c_due[index]) {
                f->overrun = true;
            } else {
                f->command = value & FRCX_COMMANDS;
                f->wire = sx7_get(s->registers, reg + 4, 1);
                f->receive = sx7_get(s->registers, reg + 44, 1);
                unsigned bytes = (f->wire & 1) ? f->receive : f->count;
                if (f->command == FRCX_STOP || bytes > FRCX_FIFO) {
                    bytes = 0;
                }
                s->i2c_due[index] = i2c_complete_at(bytes);
            }
            value &= ~FRCX_COMMANDS;
#endif
        } else if (value & I2C_GO) {
#ifdef LUMO_SX7A_488
            i2c_unattached(s, index, sx7_get(s->registers, reg + 4, 1));
#endif
            s->i2c_due[index] = i2c_complete_at(0);
        }
        value &= ~I2C_GO;
        break;
    }
    return value;
}

#endif
