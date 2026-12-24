/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Shared hardware state for the isolated SX7 ARM and 8052. Never mapped into
 * guest memory. uint32_t fields use the local emulator host's byte order. */
#ifndef LUMO_LINK_H
#define LUMO_LINK_H

#include <stdint.h>
#ifdef LUMO_SX7A_488
#include "lumo-cec-link.h"
#include "lumo-edid.h"
#include "lumo-clock.h"
#endif

#define LINK_BYTES (1024 * 1024)
#define SX7_ROM_BYTES 65536

/* What the panel converter keeps in its own flash. The host clears it with
 * a new session only, as the TV's flash outlives a loss of power. */
typedef struct {
    uint32_t saved; /* the converter has saved at least once */
    uint8_t checksum[4], current[6];
    uint8_t reserved[2];
    uint8_t table[104];
} SX7ConverterFlash;

#ifdef LUMO_SX7A_488
/* Other watchdog intervals on the same wire as the application's
 * 25-second request. Record deliveries only, never a presumed expiry. */
typedef struct {
    uint32_t count, first_seconds, last_seconds, reserved;
    uint64_t first_at, last_at;
} SX7Intervals;
#endif

typedef struct {
    uint32_t released;
    uint32_t loaded;
    uint32_t instructions;
    uint32_t requests;
    uint32_t acknowledgements;
    uint32_t responses;
    uint32_t interrupts;
    uint32_t adc_samples;
    uint8_t control;
    uint8_t tx[16];
    uint8_t rx[16];
    uint8_t rom[SX7_ROM_BYTES];
    /* Only the graphics board clocks the lamp bus. Preserve the ROM offset.
     * The high 24 bits of lamp count completed byte writes, the low 8 hold
     * the controller's output. The controller owns both words. */
    uint32_t lamp;
    uint32_t lamp_reads;
    uint32_t panel_writes;
    /* Host-owned M60-D1 button contacts. Bit zero preserves the single
     * power-key interface. Both ladders are sampled by the C52. */
    uint32_t keypad;
    /* The 488 controller owns these counts of what it does to the main
     * board: stopped by a supply drop or reset, and started again once
     * the reset has stayed released with the supply on. */
    uint32_t power_offs;
    uint32_t releases;
    /* Host observation only. The C52 counter continues over a supply cycle. */
    uint64_t clock_ticks;
    uint32_t watchdog_requests;
    /* Interactive SX7A only. The host requests a numbered IR frame. The
     * C52 simulator acknowledges only the end of the transmitted waveform. */
    uint32_t ir_request;
    uint32_t ir_complete;
#ifdef LUMO_SX7A_488
    /* Standby controller outputs in receiver order. Only the controller
     * writes these. Existing register and IR offsets remain fixed. */
    uint32_t hdmi;
    SX7DdcReport ddc[4];
    /* Debugger clock stop. Independent of standby power and of guest
     * GPIO. The host owns hold_clock and the C52 owns clock_held. */
    uint32_t hold_clock, clock_held;
    /* Host-only event times in C52 ticks. Keep all earlier offsets fixed
     * for existing processors and readers. See sim/sx7_controller.py. */
    struct {
        uint32_t sequence, stop_signal, stops, starts;
        uint64_t stopped_at, started_at, watchdog_at, watchdog_before_stop;
        uint32_t request_layout, requests, requests_before_stop, reserved;
        uint64_t first_request_at, first_before_stop;
    } power;
    /* Appended for older clients. Protected by power.sequence. */
    struct {
        uint32_t layout, reserved;
        SX7Intervals running, stopped;
    } intervals;
    /* Guest ms behind the C52's own pacing deadline, never an offset
     * between processors. The stopped peak survives a warm restart. */
    struct {
        uint32_t layout, lag_ms, peak_ms, stopped_peak_ms;
    } pacing;
    /* Cumulative delay of the shared clock, in guest ms per main
     * boot. The C52 keeps the underlying host offset across resets. */
    struct {
        uint32_t layout, running_ms, stopped_ms, reserved;
        uint64_t start_ns;
    } delay;
    SX7ClockPace sync;
    /* Appended. Virtual HDMI-CEC devices, see lumo-cec-link.h. */
    SX7CecLink cec;
    /* Appended. The latches of the C52's ports 0 to 3, low byte first. The
     * controller writes them. */
    uint32_t ports;
    /* Appended. The ARM process owns it, see lumo-frcx.h. */
    SX7ConverterFlash converter;
#endif
} SX7Link;

enum {
    SX7_KEY_POWER = 1, SX7_KEY_INPUT = 2, SX7_KEY_VOL_UP = 4, SX7_KEY_VOL_DOWN = 8,
};

/* The M60-D1 boot mailbox selects "Keypad 2x3 Combo". A bare C52 with
 * an empty mailbox selects a different ladder. Sweeping the configured
 * controller found Power at 0..175, Input at 200..425, Vol+ at 200..550
 * and Vol- at 575..650 (step 25). These are representative SAR readings,
 * not measured resistances. Approximate two contacts on the same ladder
 * by the lower reading. The C52 handles debounce, repeats and combos. */
static inline uint16_t sx7a_keypad_sample(unsigned channel, uint32_t contacts)
{
    switch (channel) {
    case 2: return contacts & SX7_KEY_POWER ? 0 : contacts & SX7_KEY_INPUT ? 250 : 1023;
    case 3: return contacts & SX7_KEY_VOL_UP ? 350 : contacts & SX7_KEY_VOL_DOWN ? 610 : 1023;
    default: return 1023;
    }
}

/* Require a new transfer in addition to the watchdog command header.
 * A retained packet can still be present on an acknowledgment edge. */
static inline int sx7a_watchdog_command(uint8_t changed, const uint8_t *packet)
{
    return (changed & 8) && packet[0] == 0x11 && packet[1] == 8 && packet[2] == 0xff &&
           packet[3] == 0x15 && packet[4] == 5;
}

#endif
