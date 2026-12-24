/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the two virtual HDMI-CEC devices say: a playback device ("Test
 * Player") and an audio system ("Test Sound Bar").
 *
 * After hot plug a device looks for a free logical address of its type and
 * announces its physical address and vendor. From then on it answers. It
 * reports address, name, vendor, CEC version and power, and follows Standby
 * and the remote's power keys. The player also handles stream path, active
 * source and menu state. The sound bar handles system audio mode, volume,
 * short audio descriptors and the audio return channel (ARC). Anything else
 * that is sent to one of them alone is refused with Feature Abort. Incomplete
 * messages are ignored.
 *
 * Only play() and standby(), which stand for buttons on the device, start a
 * conversation. The player also becomes the active source when the TV selects
 * it with Set Stream Path, as the CEC specification asks for.
 *
 * Names, vendor number and audio formats are made up. The number is from the
 * range for local use, so it is nobody's. lumo-cec-wire.h carries the
 * messages. lumo-cec.h owns the devices and publishes their state. */
#ifndef LUMO_CEC_DEVICE_H
#define LUMO_CEC_DEVICE_H

#include <initializer_list>
#include <string.h>
#include "lumo-cec-wire.h"

/* Message codes of the CEC specification that a device sends or handles. */
enum SX7CecCode : uint8_t {
    CEC_FEATURE_ABORT = 0x00, CEC_IMAGE_VIEW_ON = 0x04, CEC_STANDBY = 0x36,
    CEC_KEY_PRESSED = 0x44, CEC_KEY_RELEASED = 0x45,
    CEC_GIVE_OSD_NAME = 0x46, CEC_SET_OSD_NAME = 0x47,
    CEC_SYSTEM_AUDIO_REQUEST = 0x70, CEC_GIVE_AUDIO_STATUS = 0x71,
    CEC_SET_SYSTEM_AUDIO = 0x72, CEC_REPORT_AUDIO_STATUS = 0x7a,
    CEC_GIVE_SYSTEM_AUDIO = 0x7d, CEC_SYSTEM_AUDIO_STATUS = 0x7e,
    CEC_ROUTING_CHANGE = 0x80, CEC_ACTIVE_SOURCE = 0x82,
    CEC_GIVE_ADDRESS = 0x83, CEC_REPORT_ADDRESS = 0x84,
    CEC_REQUEST_ACTIVE_SOURCE = 0x85, CEC_SET_STREAM_PATH = 0x86,
    CEC_VENDOR_ID = 0x87, CEC_GIVE_VENDOR_ID = 0x8c,
    CEC_MENU_REQUEST = 0x8d, CEC_MENU_STATUS = 0x8e,
    CEC_GIVE_POWER = 0x8f, CEC_REPORT_POWER = 0x90,
    CEC_VERSION = 0x9e, CEC_GET_VERSION = 0x9f,
    CEC_REPORT_DESCRIPTOR = 0xa3, CEC_REQUEST_DESCRIPTOR = 0xa4,
    CEC_ARC_INITIATE = 0xc0, CEC_ARC_INITIATED = 0xc1, CEC_ARC_ENDED = 0xc2,
    CEC_ARC_REQUEST = 0xc3, CEC_ARC_REQUEST_END = 0xc4, CEC_ARC_TERMINATE = 0xc5,
    CEC_ABORT = 0xff,
};

enum { CEC_UNRECOGNIZED = 0, CEC_INVALID_OPERAND = 3, CEC_REFUSED = 4 };
enum { CEC_TV = 0, CEC_ALL = 15, CEC_NOWHERE = 0xffff };

class SX7CecDevice {
public:
    SX7CecState state = {};

    explicit SX7CecDevice(SX7CecCounts *counts = nullptr, unsigned kind = SX7_CEC_NONE,
                          uint64_t now = 0)
        : wire(counts, now)
    {
        state.kind = kind;
        state.address = SX7CecWire::UNREGISTERED;
        state.physical = CEC_NOWHERE;
        if (kind) {
            state.flags = SX7_CEC_ON;
            state.volume = kind == SX7_CEC_SOUND_BAR ? 20 : 0;
        }
    }

    bool pulls() const { return wire.pulls(); }

    /* The TV raised hot plug and offered this physical address. Look for a
     * logical address at the given time. Devices that start together must
     * not poll together, because each would find the address free. */
    void plugged(uint16_t physical, uint64_t at)
    {
        state.physical = physical;
        state.address = wire.address = SX7CecWire::UNREGISTERED;
        candidate = 0;
        polled = 0;
        due = at;
    }

    void run(uint64_t now, bool level)
    {
        if (due && now >= due) {
            due = 0;
            poll();
        }
        unsigned events = wire.run(now, level);
        if ((events & (SX7CecWire::SENT | SX7CecWire::FAILED)) && polled &&
            wire.sent.length == 1 && wire.sent.to() == polled) {
            if (events & SX7CecWire::SENT) {
                ++candidate;           /* it answered, so it is taken */
                poll();
            } else {
                state.address = wire.address = polled;
                polled = 0;
                report_address();
                report_vendor();
            }
        }
        if (events & SX7CecWire::RECEIVED) {
            receive(wire.received);
        }
    }

    /* One Touch Play: switch the TV on and show this device. */
    void play()
    {
        if (state.kind == SX7_CEC_PLAYER && registered()) {
            send(CEC_TV, {CEC_IMAGE_VIEW_ON});
            show();
        }
    }

    /* Everything on the wire goes to standby, and this device with it. */
    void standby()
    {
        if (registered()) {
            send(CEC_ALL, {CEC_STANDBY});
        }
        sleep();
    }

private:
    SX7CecWire wire;
    unsigned candidate = 0, polled = 0;
    uint64_t due = 0;

    bool registered() const { return state.address != SX7CecWire::UNREGISTERED; }

    void set(unsigned flag, bool on)
    {
        state.flags = on ? state.flags | flag : state.flags & ~flag;
    }

    void sleep() { state.flags &= SX7_CEC_MUTED; }

    void poll()
    {
        static const uint8_t players[] = {4, 8, 11, 0}, systems[] = {5, 0};
        polled = (state.kind == SX7_CEC_PLAYER ? players : systems)[candidate];
        if (polled) {
            SX7CecFrame frame = {{(uint8_t)(polled << 4 | polled)}, 1};
            wire.send(frame, 1);
        }
    }

    void send(unsigned to, std::initializer_list<unsigned> body, const char *text = "")
    {
        SX7CecFrame frame = {{(uint8_t)(state.address << 4 | to)}, 1};
        for (unsigned byte : body) {
            frame.bytes[frame.length++] = byte;
        }
        while (*text && frame.length < sizeof(frame.bytes)) {
            frame.bytes[frame.length++] = *text++;
        }
        wire.send(frame);
    }

    unsigned high() const { return state.physical >> 8; }
    unsigned low() const { return state.physical & 255u; }

    void report_address()
    {
        send(CEC_ALL, {CEC_REPORT_ADDRESS, high(), low(),
                       state.kind == SX7_CEC_PLAYER ? 4u : 5u});
    }

    void report_vendor() { send(CEC_ALL, {CEC_VENDOR_ID, 0x02, 0x4c, 0x55}); }

    void report_volume(unsigned to)
    {
        send(to, {CEC_REPORT_AUDIO_STATUS,
                  (state.flags & SX7_CEC_MUTED ? 0x80u : 0u) | state.volume});
    }

    void refuse(const SX7CecFrame &f, unsigned reason)
    {
        send(f.from(), {CEC_FEATURE_ABORT, f.bytes[1], reason});
    }

    void show()
    {
        set(SX7_CEC_ON | SX7_CEC_ACTIVE, true);
        send(CEC_ALL, {CEC_ACTIVE_SOURCE, high(), low()});
    }

    void receive(const SX7CecFrame &f)
    {
        /* Nothing can be sent to an initiator that has no address. */
        bool direct = !f.broadcast(), known = f.from() != SX7CecWire::UNREGISTERED;
        if (!registered() || (direct && !known)) {
            return;
        }
        bool handled = common(f, direct) ||
                       (state.kind == SX7_CEC_PLAYER ? player(f, direct) : sound_bar(f, direct));
        if (direct && !handled) {
            refuse(f, CEC_UNRECOGNIZED);
        }
    }

    /* These three return whether the device knows the message at all. It
     * then ignores one with missing operands or for the wrong audience. */
    bool common(const SX7CecFrame &f, bool direct)
    {
        switch (f.bytes[1]) {
        case CEC_FEATURE_ABORT:
        case CEC_KEY_RELEASED:
            return true;
        case CEC_STANDBY:
            sleep();
            return true;
        case CEC_GIVE_ADDRESS:
            if (direct) {
                report_address();
            }
            return true;
        case CEC_GIVE_VENDOR_ID:
            if (direct) {
                report_vendor();
            }
            return true;
        case CEC_GIVE_OSD_NAME:
            if (direct) {
                send(f.from(), {CEC_SET_OSD_NAME},
                     state.kind == SX7_CEC_PLAYER ? "Test Player" : "Test Sound Bar");
            }
            return true;
        case CEC_GET_VERSION:
            if (direct) {
                send(f.from(), {CEC_VERSION, 5});           /* 1.4 */
            }
            return true;
        case CEC_GIVE_POWER:
            if (direct) {
                send(f.from(), {CEC_REPORT_POWER, state.flags & SX7_CEC_ON ? 0u : 1u});
            }
            return true;
        case CEC_ABORT:
            if (direct) {
                refuse(f, CEC_REFUSED);
            }
            return true;
        case CEC_KEY_PRESSED:
            if (direct && f.length >= 3) {
                press(f.bytes[2], f.from());
            }
            return true;
        default:
            return false;
        }
    }

    void press(unsigned key, unsigned from)
    {
        state.key = key;
        ++state.presses;
        bool on = state.flags & SX7_CEC_ON;
        if (key == 0x6d || (!on && (key == 0x40 || key == 0x6b))) {
            set(SX7_CEC_ON, true);                          /* power on, or toggled */
        } else if (key == 0x6c || key == 0x40 || key == 0x6b) {
            sleep();
        } else if (on && state.kind == SX7_CEC_SOUND_BAR && key >= 0x41 && key <= 0x43) {
            bool quieter = key == 0x42;
            if (key == 0x43) {
                set(SX7_CEC_MUTED, !(state.flags & SX7_CEC_MUTED));
            } else if (quieter ? state.volume >= 2 : state.volume <= 98) {
                state.volume = quieter ? state.volume - 2 : state.volume + 2;
            }
            if (key == 0x41) {
                set(SX7_CEC_MUTED, false);
            }
            if (state.flags & SX7_CEC_SYSTEM_AUDIO) {
                report_volume(from);
            }
        }
    }

    bool player(const SX7CecFrame &f, bool direct)
    {
        /* Routing Change has the old address first and then the new one. */
        unsigned at = f.bytes[1] == CEC_ROUTING_CHANGE ? 4 : 2;
        bool here = f.length >= at + 2 && (f.bytes[at] << 8 | f.bytes[at + 1]) == state.physical;
        switch (f.bytes[1]) {
        case CEC_ROUTING_CHANGE:
        case CEC_ACTIVE_SOURCE:
        case CEC_SET_STREAM_PATH:
            if (direct || f.length < at + 2) {
                return true;
            }
            if (!here) {
                set(SX7_CEC_ACTIVE, false);
            } else if (f.bytes[1] == CEC_SET_STREAM_PATH) {
                show();
            }
            return true;
        case CEC_REQUEST_ACTIVE_SOURCE:
            if (!direct && (state.flags & SX7_CEC_ACTIVE)) {
                show();
            }
            return true;
        case CEC_MENU_REQUEST:
            if (direct && f.length >= 3) {
                send(f.from(), {CEC_MENU_STATUS, f.bytes[2] == 1 ? 1u : 0u});
            }
            return true;
        default:
            return false;
        }
    }

    bool sound_bar(const SX7CecFrame &f, bool direct)
    {
        switch (f.bytes[1]) {
        case CEC_SYSTEM_AUDIO_REQUEST:
            /* With the address of the source to amplify, or empty to stop. */
            if (direct) {
                bool on = f.length >= 4;
                set(on ? SX7_CEC_ON | SX7_CEC_SYSTEM_AUDIO : SX7_CEC_SYSTEM_AUDIO, on);
                send(CEC_ALL, {CEC_SET_SYSTEM_AUDIO, on ? 1u : 0u});
            }
            return true;
        case CEC_GIVE_SYSTEM_AUDIO:
            if (direct) {
                send(f.from(), {CEC_SYSTEM_AUDIO_STATUS,
                                state.flags & SX7_CEC_SYSTEM_AUDIO ? 1u : 0u});
            }
            return true;
        case CEC_GIVE_AUDIO_STATUS:
            if (direct) {
                report_volume(f.from());
            }
            return true;
        case CEC_REQUEST_DESCRIPTOR:
            if (direct && f.length >= 3) {
                describe(f);
            }
            return true;
        case CEC_ARC_REQUEST:
            if (direct) {
                set(SX7_CEC_ON, true);
                send(f.from(), {CEC_ARC_INITIATE});
            }
            return true;
        case CEC_ARC_REQUEST_END:
            if (direct) {
                send(f.from(), {CEC_ARC_TERMINATE});
            }
            return true;
        case CEC_ARC_INITIATED:
        case CEC_ARC_ENDED:
            if (direct) {
                set(SX7_CEC_ARC, f.bytes[1] == CEC_ARC_INITIATED);
            }
            return true;
        default:
            return false;
        }
    }

    /* CTA-861 short audio descriptors for stereo PCM (32 to 48 kHz, 16 to 24
     * bits) and six channels of AC-3 (640 kbit/s). */
    void describe(const SX7CecFrame &f)
    {
        SX7CecFrame out = {{(uint8_t)(state.address << 4 | f.from()), CEC_REPORT_DESCRIPTOR}, 2};
        static const uint8_t formats[][3] = {{0x09, 7, 7}, {0x15, 7, 80}};
        for (unsigned i = 2; i < f.length && i < 6; ++i) {
            for (const uint8_t *format : formats) {
                if (f.bytes[i] == format[0] >> 3) {
                    memcpy(out.bytes + out.length, format, 3);
                    out.length += 3;
                }
            }
        }
        if (out.length > 2) {
            wire.send(out);
        } else {
            refuse(f, CEC_INVALID_OPERAND);
        }
    }
};

#endif
