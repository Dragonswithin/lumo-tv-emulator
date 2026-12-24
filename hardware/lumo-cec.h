/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The M60-D1's HDMI-CEC wire inside the controller's process. It joins the
 * TV's software-driven pin with the virtual devices, and it is their only
 * connection to the host.
 *
 * run() combines what the TV and the devices pull and lets everybody see the
 * level. The hook in lumo-8052.h calls it at each change of the TV's pin and
 * every few microseconds in between, with the controller's clock. sample()
 * runs about twice per millisecond. It takes the host's selection and
 * requests from SX7Link, follows hot plug, and publishes the report of
 * lumo-cec-link.h. Nothing here changes a message or the TV's own pin.
 *
 * A device learns its physical address from the EDID that the controller
 * serves at its socket. HDMI 5 has its EDID and hot plug in the FRCX, out of
 * this process's reach, so a device there assumes 5.0.0.0 and does not wait.
 * The sockets are joined to one wire without delay or resistance. */
#ifndef LUMO_CEC_H
#define LUMO_CEC_H

#include <string.h>
#include "lumo-cec-device.h"
#include "lumo-link.h"

class SX7CecBus {
public:
    /* What pulls the wire low now. */
    bool tv = false, held = false;

    /* Returns whether a device holds the wire low. */
    bool run(uint64_t now, bool tv_low)
    {
        bool before;
        tv = tv_low;
        do {
            before = held;
            bool level = !(tv || before);
            held = false;
            for (SX7CecDevice &device : devices) {
                if (device.state.kind) {
                    device.run(now, level);
                    held |= device.pulls();
                }
            }
            if (monitor.run(now, level)) {
                log(now);
            }
        } while (held != before);
        return held;
    }

    template <typename RAM>
    void sample(RAM *ram, SX7Link *link, uint64_t now)
    {
        SX7CecLink *shared = &link->cec;
        uint32_t wanted = __atomic_load_n(&shared->wanted, __ATOMIC_ACQUIRE);
        uint32_t lines = __atomic_load_n(&link->hdmi, __ATOMIC_ACQUIRE);
        for (unsigned i = 0; i < SX7_CEC_SOCKETS; ++i) {
            unsigned kind = (wanted >> (4 * i)) & 15;
            if (kind > SX7_CEC_SOUND_BAR) {
                kind = SX7_CEC_NONE;
            }
            if (devices[i].state.kind != kind) {
                devices[i] = SX7CecDevice(&counts, kind, now);
                ready &= ~(1u << i);
            }
            bool high = i == 4 || hot_plug(lines, i);
            if (high && kind && !(ready & (1u << i))) {
                uint16_t address = i == 4 ? 0x5000 : physical(ram, i);
                if (address != CEC_NOWHERE) {
                    /* One device after the other, so that two of a kind
                     * cannot claim the same logical address. */
                    devices[i].plugged(address, now + sx7_cec_ticks(100000 + 250000 * i));
                }
            }
            ready = high && kind ? ready | 1u << i : ready & ~(1u << i);
        }
        uint32_t request = __atomic_load_n(&shared->request, __ATOMIC_ACQUIRE);
        unsigned socket = (request >> 4) & 15;
        if (request != handled) {
            handled = request;
            if (socket < SX7_CEC_SOCKETS && devices[socket].state.kind) {
                if ((request & 15) == SX7_CEC_PLAY) {
                    devices[socket].play();
                } else if ((request & 15) == SX7_CEC_STANDBY) {
                    devices[socket].standby();
                }
            }
        }
        publish(shared);
    }

private:
    SX7CecCounts counts = {};
    SX7CecDevice devices[SX7_CEC_SOCKETS];
    SX7CecWire monitor{&counts, 0, true};
    SX7CecMessage messages[SX7_CEC_LOG] = {};
    unsigned ready = 0;
    uint32_t handled = 0;

    /* Receivers 0 to 3 serve HDMI 2, 3, 1 and 4. */
    static unsigned receiver(unsigned socket)
    {
        static const uint8_t order[] = {2, 0, 1, 3};
        return order[socket];
    }

    /* Hot plug is high and the EDID behind it is complete. */
    static bool hot_plug(uint32_t lines, unsigned socket)
    {
        uint32_t bits = 0x101u << receiver(socket);
        return (lines & bits) == bits;
    }

    /* The address follows the HDMI identifier in the vendor block of the
     * EDID's extension. lumo-edid.h has checked the block lengths. */
    template <typename RAM>
    static uint16_t physical(RAM *ram, unsigned socket)
    {
        unsigned at = 0xfc00 + 256 * receiver(socket) + 128;
        unsigned end = at + (ram->get(at + 2) & 127u);
        for (unsigned p = at + 4; p < end; p += 1 + (ram->get(p) & 31u)) {
            unsigned tag = ram->get(p);
            if (tag >> 5 == 3 && (tag & 31) >= 5 && ram->get(p + 1) == 0x03 &&
                ram->get(p + 2) == 0x0c && ram->get(p + 3) == 0) {
                unsigned address = ram->get(p + 4) << 8 | ram->get(p + 5);
                return address ? address : (unsigned)CEC_NOWHERE;
            }
        }
        return CEC_NOWHERE;
    }

    void log(uint64_t now)
    {
        const SX7CecFrame &f = monitor.received;
        if (f.length == 1 && monitor.complete) {
            ++counts.polls;
            return;
        }
        if (!monitor.accepted) {
            ++counts.unanswered;
        }
        if (f.length > 1) {
            SX7CecMessage &entry = messages[counts.messages++ % SX7_CEC_LOG];
            entry.at = now;
            memcpy(entry.bytes, f.bytes, sizeof(entry.bytes));
            memset(entry.bytes + f.length, 0, sizeof(entry.bytes) - f.length);
            entry.length = f.length;
            entry.accepted = monitor.accepted;
        }
    }

    /* Only this process writes the report, so its last copy is there. */
    void publish(SX7CecLink *out)
    {
        SX7CecState states[SX7_CEC_SOCKETS];
        for (unsigned i = 0; i < SX7_CEC_SOCKETS; ++i) {
            states[i] = devices[i].state;
        }
        if (!out->begin || memcmp(out->devices, states, sizeof(states)) ||
            memcmp(&out->counts, &counts, sizeof(counts))) {
            uint32_t tag = out->begin + 1 ? out->begin + 1 : 1;
            __atomic_store_n(&out->begin, tag, __ATOMIC_SEQ_CST);
            memcpy(out->devices, states, sizeof(states));
            out->counts = counts;
            memcpy(out->log, messages, sizeof(messages));
            __atomic_store_n(&out->end, tag, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&out->handled, handled, __ATOMIC_RELEASE);
    }
};

#endif
