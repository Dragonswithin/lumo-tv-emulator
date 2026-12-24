/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A synthetic TV at the other end of the virtual HDMI-CEC wire, for
 * tests/sx7a_cec.cpp and tests/sx7a_cec_wire.cpp.
 *
 * Tv pulls and samples the wire with the times that a check chooses, from
 * the nominal ones to the limits of the CEC specification, and measures
 * every bit that a device sends. It also plays what surrounds the devices in
 * the controller's process: the clock of the hook in hardware/lumo-8052.h,
 * the controller's memory with the EDID of each receiver, and the host's end
 * of the link. Pair adds a player and a sound bar that have announced
 * themselves. Times are microseconds on the simulated clock unless a name
 * says otherwise. No TV firmware is involved. */
#ifndef SX7A_CEC_TV_H
#define SX7A_CEC_TV_H

#include <cassert>
#include <cstdio>
#include <vector>
#define LUMO_SX7A_488 1
#include "../hardware/lumo-cec.h"

typedef std::vector<uint8_t> Bytes;

/* Microseconds, except that each limit is a step inside the specification's. */
struct Timing {
    unsigned start_low, start, one, zero, bit, sample;
};
static const Timing NOMINAL = {3700, 4500, 600, 1500, 2400, 1050};
static const Timing SHORTEST = {3510, 4310, 410, 1310, 2060, 860};
static const Timing LONGEST = {3890, 4690, 790, 1690, 2740, 1240};

struct Ram {
    uint8_t bytes[0x10000];
    uint8_t get(unsigned at) const { return bytes[at]; }
};

struct Heard {
    Bytes bytes;
    bool complete;
    uint64_t began, last;   /* falling edges of the start and of the last bit */
};

struct Tv {
    SX7Link link = {};
    Ram ram = {};
    SX7CecBus bus;
    uint64_t now = 0, sampled = 0, released = 0;
    bool low = false, deaf = false;
    unsigned ack_delay = 100;

    static uint64_t us(uint64_t n) { return n * SX7A_C52_HZ / 1000000; }
    bool wire() const { return low || bus.held; }

    /* The TV has HDMI 1 to 4 on receivers 2, 0, 1 and 3. */
    void raise(unsigned receiver, unsigned address)
    {
        uint8_t *e = ram.bytes + 0xfc00 + 256 * receiver + 128;
        const uint8_t block[] = {2, 3, 13, 0, 0x41, 16, 0x66, 3, 12, 0,
                                 (uint8_t)(address >> 8), (uint8_t)address, 0};
        memcpy(e, block, sizeof(block));
        link.hdmi |= 0x111u << receiver;
    }

    void want(unsigned socket, unsigned kind)
    {
        link.cec.wanted = (link.cec.wanted & ~(15u << (4 * socket))) | kind << (4 * socket);
    }

    void ask(unsigned socket, unsigned action)
    {
        link.cec.request = ((link.cec.request >> 8) + 1) << 8 | socket << 4 | action;
    }

    /* The hook runs the wire at each change of the TV's pin and at least
     * every 9 us, and the host's part every half millisecond. */
    void until(uint64_t end)
    {
        while (now < end) {
            now = now + us(9) < end ? now + us(9) : end;
            bool held = bus.held;
            if (!bus.run(now, low) && held) {
                released = now;
            }
            if (now - sampled >= us(500)) {
                sampled = now;
                bus.sample(&ram, &link, now);
            }
        }
    }

    void wait(unsigned long time) { until(now + us(time)); }

    void pull(bool level)
    {
        low = level;
        bus.run(now, low);
    }

    bool bit(bool one, const Timing &t)
    {
        uint64_t start = now;
        pull(true);
        until(start + us(one ? t.one : t.zero));
        pull(false);
        until(start + us(t.sample));
        bool level = !wire();
        until(start + us(t.bit));
        return level;
    }

    void start(const Timing &t)
    {
        uint64_t began = now;
        pull(true);
        until(began + us(t.start_low));
        pull(false);
        until(began + us(t.start));
    }

    /* Whether the receivers took every block. The TV does not arbitrate. */
    bool send(const Bytes &bytes, const Timing &t = NOMINAL)
    {
        start(t);
        for (size_t i = 0; i < bytes.size(); ++i) {
            for (int j = 7; j >= 0; --j) {
                bit(bytes[i] >> j & 1, t);
            }
            bit(i + 1 == bytes.size(), t);
            if (bit(true, t) != ((bytes[0] & 15) == 15)) {
                return false;
            }
        }
        return true;
    }

    /* A step of slack, because the wire is only looked at that often. */
    static bool within(uint64_t period, unsigned least, unsigned most)
    {
        return period + us(10) >= us(least) && period <= us(most) + us(10);
    }

    bool falls(uint64_t limit)
    {
        while (!wire() && now < limit) {
            wait(5);
        }
        return wire();
    }

    /* Follow one message and measure each bit against the limits for senders,
     * which are those of the specification. Messages to the TV are accepted. */
    Heard hear(unsigned ms = 100, const Timing &t = NOMINAL)
    {
        Heard h = {{}, false, 0, 0};
        if (!falls(now + us(1000ul * ms))) {
            return h;
        }
        uint64_t fell = h.began = now;
        while (wire()) {
            wait(5);
        }
        assert(within(now - fell, 3500, 3900));
        assert(falls(fell + us(4800)) && within(now - fell, 4300, 4700));
        for (;;) {
            unsigned value = 0;
            bool last = false;
            for (unsigned i = 0; i < 10; ++i) {
                h.last = fell = now;
                bool answer = i == 9 && !deaf && !(h.bytes[0] & 15);
                if (answer) {
                    wait(ack_delay);
                    pull(true);
                }
                until(fell + us(t.sample));
                bool one = !wire();
                if (answer) {
                    until(fell + us(t.zero));
                    pull(false);
                }
                while (bus.held) {
                    wait(5);
                }
                if (i < 9) {
                    assert(one ? within(released - fell, 400, 800) : within(released - fell, 1300, 1700));
                }
                if (i < 8) {
                    value = value << 1 | one;
                } else if (i == 8) {
                    h.bytes.push_back(value);
                    last = one;
                } else if (last) {
                    h.complete = true;
                    return h;
                }
                if (!falls(fell + us(2800))) {
                    return h;   /* it gave up */
                }
                assert(within(now - fell, 2050, 2750));
            }
        }
    }

    void expect(const Bytes &bytes, const Timing &t = NOMINAL, unsigned ms = 100)
    {
        Heard h = hear(ms, t);
        if (h.bytes != bytes || !h.complete) {
            printf("expected");
            for (uint8_t b : bytes) {
                printf(" %02x", b);
            }
            printf(", heard");
            for (uint8_t b : h.bytes) {
                printf(" %02x", b);
            }
            printf(h.complete ? "\n" : " (cut off)\n");
            fflush(stdout);
            assert(!"unexpected message");
        }
    }

    void quiet(unsigned ms = 100) { assert(hear(ms).bytes.empty()); }

    /* The two polls that find an address free, and the announcement. */
    void announces(uint8_t address, unsigned physical, uint8_t type)
    {
        uint8_t all = address << 4 | 15, poll = address << 4 | address;
        expect({poll}, NOMINAL, 2000);
        expect({poll});
        expect({all, 0x84, (uint8_t)(physical >> 8), (uint8_t)physical, type});
        expect({all, 0x87, 0x02, 0x4c, 0x55});
    }

    const SX7CecState &state(unsigned socket) const { return link.cec.devices[socket]; }
};

/* A player at HDMI 2 and a sound bar at HDMI 1, both announced. */
struct Pair : Tv {
    Pair()
    {
        want(1, SX7_CEC_PLAYER);
        want(0, SX7_CEC_SOUND_BAR);
        raise(2, 0x1000);
        raise(0, 0x2000);
        announces(5, 0x1000, 5);
        announces(4, 0x2000, 4);
        wait(40000);
    }

    void answers(const Bytes &message, const Bytes &reply, const Timing &t = NOMINAL)
    {
        assert(send(message, t));
        expect(reply, t);
        wait(20000);
    }

    void ignores(const Bytes &message)
    {
        assert(send(message));
        quiet();
    }
};

#endif
