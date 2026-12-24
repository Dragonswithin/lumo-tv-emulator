/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check what the virtual HDMI-CEC devices say to a synthetic TV.
 *
 * Covers hot plug and the choice of an address, the answers of both devices
 * at nominal, shortest and longest bit times, what they ignore, remote keys,
 * system audio and the audio return channel, the active source, the host's
 * selection and requests, and the report with its layout.
 * tests/sx7a_cec_wire.cpp has the rules of the wire, tests/sx7a_c52.cpp the
 * controller's pin and interrupt, and tests/test_cec.py the host's side. */
#include <cstddef>
#include "sx7a_cec_tv.h"

static_assert(offsetof(SX7Link, cec) == 66128 && sizeof(SX7CecLink) == 608,
              "CEC section in sim/sx7a_cec.py");
static_assert(offsetof(SX7CecLink, begin) == 12 && offsetof(SX7CecLink, devices) == 16 &&
              offsetof(SX7CecLink, counts) == 56 && offsetof(SX7CecLink, log) == 88 &&
              offsetof(SX7CecLink, end) == 604, "CEC report in sim/sx7a_cec.py");
static_assert(sizeof(SX7CecState) == 8 && offsetof(SX7CecState, physical) == 6 &&
              sizeof(SX7CecMessage) == 32 && offsetof(SX7CecMessage, length) == 24,
              "CEC rows in sim/sx7a_cec.py");
static_assert(offsetof(SX7Link, ports) == 66736, "port latches in sim/sx7_controller.py");
static_assert(offsetof(SX7Link, cec) + sizeof(SX7CecLink) <= LINK_BYTES, "the link fits its file");

static void hot_plug()
{
    Tv tv;
    tv.wait(50000);
    assert(tv.link.cec.begin == 1 && tv.link.cec.end == 1 && !tv.state(1).kind);
    /* Nobody is there to answer, and a socket without hot plug stays silent. */
    assert(!tv.send({0x04}) && tv.send({0x0f, 0x85}));
    tv.want(1, SX7_CEC_PLAYER);
    tv.quiet(1000);
    assert(!tv.send({0x04}));
    assert(tv.state(1).kind == SX7_CEC_PLAYER && tv.state(1).address == 15);
    assert(tv.state(1).physical == 0xffff);
    /* Hot plug without a finished EDID is not enough. */
    tv.raise(0, 0x2000);
    tv.link.hdmi &= ~0x100u;
    tv.quiet(1000);
    tv.link.hdmi |= 0x100;
    tv.announces(4, 0x2000, 4);
    assert(tv.send({0x04}) && tv.state(1).address == 4 && tv.state(1).physical == 0x2000);
    /* More players find the lower addresses taken. */
    tv.want(2, SX7_CEC_PLAYER);
    tv.raise(1, 0x3000);
    tv.expect({0x44}, NOMINAL, 2000);
    tv.announces(8, 0x3000, 4);
    tv.want(3, SX7_CEC_PLAYER);
    tv.raise(3, 0x4000);
    tv.expect({0x44}, NOMINAL, 2000);
    tv.expect({0x88});
    tv.announces(11, 0x4000, 4);
    /* HDMI 5 has no hot plug here, and no fourth address for a player. */
    tv.want(4, SX7_CEC_PLAYER);
    tv.expect({0x44}, NOMINAL, 2000);
    tv.expect({0x88});
    tv.expect({0xbb});
    tv.quiet(500);
    assert(tv.state(4).address == 15 && tv.state(4).physical == 0x5000);
    /* The address stays while hot plug is low. A new pulse announces it again. */
    tv.link.hdmi &= ~1u;
    tv.quiet();
    assert(tv.send({0x04}));
    tv.link.hdmi |= 1;
    tv.announces(4, 0x2000, 4);
    /* An unplugged device is gone, whatever it was doing. */
    tv.want(1, SX7_CEC_NONE);
    tv.want(2, 9);
    tv.wait(1000);
    assert(!tv.send({0x04}));
    assert(!tv.send({0x08}));
    assert(tv.send({0x0b}) && !tv.state(1).kind && !tv.state(2).kind);
}

static void answers(const Timing &t)
{
    Pair tv;
    tv.answers({0x04, 0x83}, {0x4f, 0x84, 0x20, 0x00, 4}, t);
    tv.answers({0x05, 0x83}, {0x5f, 0x84, 0x10, 0x00, 5}, t);
    tv.answers({0x04, 0x46}, {0x40, 0x47, 'T', 'e', 's', 't', ' ', 'P', 'l', 'a', 'y', 'e', 'r'}, t);
    tv.answers({0x05, 0x46}, {0x50, 0x47, 'T', 'e', 's', 't', ' ', 'S', 'o', 'u', 'n', 'd', ' ',
                              'B', 'a', 'r'}, t);
    tv.answers({0x04, 0x8c}, {0x4f, 0x87, 0x02, 0x4c, 0x55}, t);
    tv.answers({0x05, 0x9f}, {0x50, 0x9e, 5}, t);
    tv.answers({0x04, 0x8f}, {0x40, 0x90, 0}, t);
    tv.answers({0x04, 0x8d, 2}, {0x40, 0x8e, 0}, t);
    tv.answers({0x04, 0xff}, {0x40, 0x00, 0xff, 4}, t);
    /* A longest message, and one that neither device knows. */
    Bytes text = {0x05, 0x64};
    text.resize(16, 0x55);
    tv.answers(text, {0x50, 0x00, 0x64, 0}, t);
    tv.answers({0x04, 0xc3}, {0x40, 0x00, 0xc3, 0}, t);
}

static void ignored()
{
    Pair tv;
    tv.ignores({0x04, 0x00, 0x83, 4});       /* an abort is not answered */
    tv.ignores({0x04, 0x44});                /* a key without a code */
    tv.ignores({0x0f, 0x32, 'e', 'n', 'g'});
    tv.ignores({0x0f, 0x83});                /* a question for one device only */
    tv.ignores({0x04, 0x82, 0x20, 0x00});    /* and an announcement for all */
    tv.ignores({0x0f, 0x85});                /* nobody is the active source */
    /* An initiator without an address cannot be answered. */
    tv.ignores({0xf4, 0x8f});
    assert(!tv.state(1).presses && tv.state(1).flags == SX7_CEC_ON);
}

static void remote_control()
{
    Pair tv;
    assert(tv.send({0x04, 0x44, 0x01}));     /* up */
    tv.wait(30000);
    assert(tv.send({0x04, 0x45}));
    tv.quiet();
    assert(tv.state(1).key == 1 && tv.state(1).presses == 1);
    /* Without system audio the volume changes silently. */
    assert(tv.send({0x05, 0x44, 0x41}));
    tv.quiet();
    assert(tv.state(0).volume == 22);
    tv.answers({0x05, 0x71}, {0x50, 0x7a, 22});
    tv.answers({0x05, 0x7d}, {0x50, 0x7e, 0});
    tv.answers({0x05, 0x70, 0x20, 0x00}, {0x5f, 0x72, 1});
    tv.answers({0x05, 0x7d}, {0x50, 0x7e, 1});
    tv.answers({0x05, 0x44, 0x42}, {0x50, 0x7a, 20});
    tv.answers({0x05, 0x44, 0x43}, {0x50, 0x7a, 0x80 | 20});
    assert(tv.state(0).flags == (SX7_CEC_ON | SX7_CEC_SYSTEM_AUDIO | SX7_CEC_MUTED));
    tv.answers({0x05, 0x44, 0x41}, {0x50, 0x7a, 22});
    tv.answers({0x05, 0x70}, {0x5f, 0x72, 0});
    for (unsigned i = 0; i < 45; ++i) {
        assert(tv.send({0x05, 0x44, 0x41}));
        tv.wait(30000);
    }
    tv.answers({0x05, 0x71}, {0x50, 0x7a, 100});
    /* Power keys, and Standby from the TV to everybody. */
    assert(tv.send({0x04, 0x44, 0x6c}));
    tv.wait(30000);
    tv.answers({0x04, 0x8f}, {0x40, 0x90, 1});
    assert(tv.send({0x04, 0x44, 0x6d}));
    tv.wait(30000);
    tv.answers({0x04, 0x8f}, {0x40, 0x90, 0});
    tv.ignores({0x0f, 0x36});
    tv.answers({0x05, 0x8f}, {0x50, 0x90, 1});
    assert(!tv.state(0).flags && !tv.state(1).flags);
    tv.answers({0x05, 0x70, 0x20, 0x00}, {0x5f, 0x72, 1});
    tv.answers({0x05, 0x8f}, {0x50, 0x90, 0});
}

static void return_channel()
{
    Pair tv;
    tv.answers({0x05, 0xa4, 1}, {0x50, 0xa3, 0x09, 7, 7});
    tv.answers({0x05, 0xa4, 10, 2, 1}, {0x50, 0xa3, 0x15, 7, 80, 0x09, 7, 7});
    tv.answers({0x05, 0xa4, 10}, {0x50, 0x00, 0xa4, 3});
    tv.answers({0x05, 0xc3}, {0x50, 0xc0});
    assert(!(tv.state(0).flags & SX7_CEC_ARC));
    tv.ignores({0x05, 0xc1});
    assert(tv.state(0).flags & SX7_CEC_ARC);
    tv.answers({0x05, 0xc4}, {0x50, 0xc5});
    assert(tv.state(0).flags & SX7_CEC_ARC);
    tv.ignores({0x05, 0xc2});
    assert(!(tv.state(0).flags & SX7_CEC_ARC));
}

static void sources()
{
    Pair tv;
    /* The TV selects the player, asks who is shown and then goes elsewhere. */
    tv.answers({0x0f, 0x86, 0x20, 0x00}, {0x4f, 0x82, 0x20, 0x00});
    assert(tv.state(1).flags == (SX7_CEC_ON | SX7_CEC_ACTIVE));
    tv.answers({0x0f, 0x85}, {0x4f, 0x82, 0x20, 0x00});
    tv.ignores({0x0f, 0x80, 0x10, 0x00, 0x20, 0x00});
    assert(tv.state(1).flags & SX7_CEC_ACTIVE);
    tv.ignores({0x0f, 0x80, 0x20, 0x00, 0x10, 0x00});
    assert(tv.state(1).flags == SX7_CEC_ON);
    tv.ignores({0x0f, 0x85});
    /* A device starts a conversation only for its user. */
    tv.quiet(3000);
    tv.ask(1, SX7_CEC_PLAY);
    tv.expect({0x40, 0x04});
    tv.expect({0x4f, 0x82, 0x20, 0x00});
    tv.wait(1000);
    assert(tv.link.cec.handled == tv.link.cec.request && (tv.state(1).flags & SX7_CEC_ACTIVE));
    tv.ignores({0x0f, 0x82, 0x00, 0x00});
    assert(!(tv.state(1).flags & SX7_CEC_ACTIVE));
    tv.ask(0, SX7_CEC_PLAY);                 /* not a source */
    tv.quiet();
    tv.ask(0, SX7_CEC_STANDBY);
    tv.expect({0x5f, 0x36});
    tv.wait(1000);
    assert(!tv.state(0).flags && !tv.state(1).flags);
    tv.ask(2, SX7_CEC_STANDBY);              /* an empty socket */
    tv.quiet();
    assert(tv.link.cec.handled == tv.link.cec.request);
}

static void report()
{
    Pair tv;
    const SX7CecLink &cec = tv.link.cec;
    tv.wait(1000);
    uint32_t messages = cec.counts.messages, polls = cec.counts.polls;
    assert(messages == 4 && polls == 4 && cec.begin == cec.end && !cec.counts.errors);
    const SX7CecMessage &first = cec.log[0];
    assert(first.length == 5 && first.bytes[0] == 0x5f && first.bytes[1] == 0x84 && first.accepted);
    for (unsigned i = 0; i < 20; ++i) {
        tv.answers({0x04, 0x8f}, {0x40, 0x90, 0});
    }
    assert(cec.counts.messages == messages + 40 && cec.counts.polls == polls);
    const SX7CecMessage &newest = cec.log[(cec.counts.messages - 1) % SX7_CEC_LOG];
    assert(newest.length == 3 && newest.bytes[1] == 0x90 && newest.at < tv.now);
    assert(!newest.bytes[3] && newest.at > tv.now - Tv::us(40000));
    /* The host may read at any time, but nothing changes without news. */
    uint32_t tag = cec.begin;
    tv.wait(50000);
    assert(cec.begin == tag && cec.end == tag);
    assert(!tv.send({0x03}));
    tv.wait(1000);
    assert(cec.counts.polls == polls + 1 && cec.begin == tag + 1);
}

int main()
{
    hot_plug();
    answers(NOMINAL);
    answers(SHORTEST);
    answers(LONGEST);
    ignored();
    remote_control();
    return_channel();
    sources();
    report();
}
