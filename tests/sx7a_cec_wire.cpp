/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the rules of the virtual HDMI-CEC wire in hardware/lumo-cec-wire.h.
 *
 * Covers the waiting times before a message, retries, the limits of the bit
 * times that a device accepts, the pulse that reports a broken bit, and
 * arbitration between the TV and a device and between two devices. The
 * synthetic TV of tests/sx7a_cec_tv.h measures what the devices send.
 * tests/sx7a_cec.cpp checks what the messages say. */
#include "sx7a_cec_tv.h"

static void signal_free_time()
{
    Pair tv;
    const uint64_t bit = Tv::us(2400), step = Tv::us(20);
    /* A new initiator waits five bits after the start of the last bit. */
    assert(tv.send({0x04, 0x8f}));
    uint64_t last = tv.now - Tv::us(NOMINAL.bit);
    Heard h = tv.hear();
    assert(h.complete && h.began >= last + 5 * bit && h.began <= last + 5 * bit + step);
    /* The same one waits seven before its next message. */
    tv.wait(50000);
    tv.ask(1, SX7_CEC_PLAY);
    Heard first = tv.hear(), second = tv.hear();
    assert(first.complete && second.complete);
    assert(second.began >= first.last + 7 * bit && second.began <= first.last + 7 * bit + step);
    /* A refused message comes again after three, five times at most. */
    tv.wait(50000);
    assert(!tv.link.cec.counts.retries && !tv.link.cec.counts.failed);
    tv.deaf = true;
    assert(tv.send({0x04, 0x8f}));
    for (unsigned i = 0; i < 6; ++i) {
        h = tv.hear();
        assert(!h.complete && h.bytes == Bytes{0x40});
        assert(!i || (h.began >= last + 3 * bit && h.began <= last + 3 * bit + step));
        last = h.last;
    }
    tv.deaf = false;
    tv.quiet();
    assert(tv.link.cec.counts.retries == 5 && tv.link.cec.counts.failed == 1);
    assert(tv.link.cec.counts.unanswered == 6);
    tv.answers({0x04, 0x8f}, {0x40, 0x90, 0});
}

static void limits()
{
    /* The TV's acknowledgement may start late and end early or late. */
    for (unsigned delay : {0u, 340u}) {
        Pair tv;
        tv.ack_delay = delay;
        for (const Timing &t : {SHORTEST, NOMINAL, LONGEST}) {
            tv.answers({0x04, 0x8f}, {0x40, 0x90, 0}, t);
        }
    }
    /* A start bit outside the limits starts nothing. */
    for (Timing t : {Timing{3470, 4500, 600, 1500, 2400, 1050}, Timing{3930, 4500, 600, 1500, 2400, 1050},
                     Timing{3700, 4270, 600, 1500, 2400, 1050}, Timing{3700, 4730, 600, 1500, 2400, 1050}}) {
        Pair tv;
        assert(!tv.send({0x04}, t));
        tv.quiet();
        assert(!tv.link.cec.counts.errors && tv.send({0x04}));
    }
    /* A bit that is too long ends the message. */
    Pair tv;
    assert(!tv.send({0x04, 0x8f}, Timing{3700, 4500, 600, 1500, 2780, 1050}));
    tv.quiet();
    assert(tv.link.cec.counts.errors == 1);
    tv.answers({0x04, 0x8f}, {0x40, 0x90, 0});
}

static void line_error()
{
    Pair tv;
    /* A spike in a bit that the TV sends to the player. Both devices report
     * it with a pulse of 1.4 to 1.6 bits, and the message is lost. */
    tv.start(NOMINAL);
    tv.bit(false, NOMINAL);
    uint64_t start = tv.now;
    tv.pull(true);
    tv.until(start + Tv::us(600));
    tv.pull(false);
    tv.until(start + Tv::us(1900));
    uint64_t spike = tv.now;
    tv.pull(true);
    tv.wait(50);
    tv.pull(false);
    assert(tv.bus.held);
    while (tv.bus.held) {
        tv.wait(5);
    }
    assert(Tv::within(tv.now - spike, 3360, 3840));
    tv.quiet();
    assert(tv.link.cec.counts.errors == 1);
    tv.answers({0x04, 0x8f}, {0x40, 0x90, 0});
    /* The same while a device sends. It stops and starts again. */
    assert(tv.send({0x04, 0x46}));
    assert(tv.falls(tv.now + Tv::us(50000)));
    tv.wait(4500 + 2400 + 1900);
    tv.pull(true);
    tv.wait(3600);
    tv.pull(false);
    Heard h = tv.hear();
    assert(h.complete && h.bytes.size() == 13 && tv.link.cec.counts.errors == 2);
}

static void arbitration()
{
    /* The TV starts within the time that both cannot notice each other. Its
     * address is the lowest, so it wins, and the device has to follow. */
    for (unsigned late : {0u, 60u, 150u}) {
        Pair tv;
        assert(tv.send({0x04, 0x83}));
        assert(tv.falls(tv.now + Tv::us(50000)));
        tv.wait(late);
        assert(tv.send({0x04, 0x8f}));
        assert(tv.link.cec.counts.lost == 1);
        tv.expect({0x4f, 0x84, 0x20, 0x00, 4});
        tv.expect({0x40, 0x90, 0});
    }
    /* Two devices that wait for the same free wire. The lower address wins.
     * The TV has the last word before, so neither has to wait longer. */
    Pair tv;
    tv.ignores({0x0f, 0x85});
    tv.pull(true);
    tv.ask(0, SX7_CEC_STANDBY);
    tv.wait(600);
    tv.ask(1, SX7_CEC_STANDBY);
    tv.wait(600);
    tv.pull(false);
    tv.expect({0x4f, 0x36});
    tv.expect({0x5f, 0x36});
    assert(tv.link.cec.counts.lost == 1 && !tv.link.cec.counts.retries);
}

int main()
{
    signal_free_time();
    limits();
    line_error();
    arbitration();
}
