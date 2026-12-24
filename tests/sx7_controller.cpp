/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The standby controller of hardware/lumo-8052.h with small programs of our
 * own: mailbox, ADC, replies and, on the M60-D1, infrared, supply and
 * watchdog requests. The core has its own test, tests/sx7_c52.cpp. The panel
 * bus is covered by tests/sx7b_lamp.cpp and the CEC wire by the tests around
 * lumo-cec.h and tests/test_controller.py. */
#include <cassert>
#include <initializer_list>
#include <memory>
#include "../hardware/lumo-8052.h"

struct Bench {
    std::unique_ptr<SX7Link> shared{new SX7Link()};
    uint8_t panel[4] = {};
    std::unique_ptr<SX7Controller> controller{new SX7Controller(shared.get(), panel)};
    SX7Link &link = *shared;
    SX7C52 &cpu = controller->cpu;

    explicit Bench(std::initializer_list<uint8_t> program)
    {
        unsigned at = 0;
        for (uint8_t byte : program) {
            cpu.rom[at++] = byte;
        }
    }

    void run(unsigned steps = 1)
    {
        while (steps--) {
            controller->step();
        }
    }
};

/* What the main processor writes arrives with the next change of its lines. */
static void mailbox()
{
    Bench b({0x80, 0xfe});  /* SJMP $ */
    for (unsigned i = 0; i < 16; ++i) {
        b.link.tx[i] = 0xa0 + i;
    }
    b.run(5000);
    assert(!b.cpu.xram.bytes[0xf810] && !b.cpu.sfr[0xb2]);
    b.cpu.sfr[0xb2] = 0xfc;
    b.link.control = 8;
    b.run();
    for (unsigned i = 0; i < 16; ++i) {
        assert(b.cpu.xram.bytes[0xf810 + i] == 0xa0 + i);
    }
    assert(b.cpu.sfr[0xb2] == 0xfe);
    b.link.tx[0] = 0x11;
    b.run();
    assert(b.cpu.xram.bytes[0xf810] == 0xa0);
    b.link.control = 16;
    b.run();
    assert(b.cpu.xram.bytes[0xf810] == 0x11 && b.cpu.sfr[0xb2] == 0xfd);
}

/* Bit 6 of SFR 0xf4 announces a reply, bit 7 a message of its own. */
static void replies()
{
    /* MOV DPTR,#0f805h, MOV A,#5ah, MOVX @DPTR,A, ORL 0f4h,#40h,
     * ORL 0f4h,#80h, ANL 0f4h,#3fh, ORL 0f4h,#0c0h, SJMP $ */
    Bench b({0x90, 0xf8, 0x05, 0x74, 0x5a, 0xf0, 0x43, 0xf4, 0x40, 0x43, 0xf4, 0x80,
             0x53, 0xf4, 0x3f, 0x43, 0xf4, 0xc0, 0x80, 0xfe});
    b.run(4);
    assert(!b.link.responses && !b.link.rx[5]);
    b.run();
    assert(b.link.responses == 1 && !b.link.interrupts && b.link.rx[5] == 0x5a);
    b.run();
    assert(b.link.responses == 1 && b.link.interrupts == 1 && b.link.instructions == 6);
    b.run(2);
    assert(b.link.responses == 2 && b.link.interrupts == 2);
    /* The host sees the bytes and the count now and then without them. */
    b.cpu.xram.bytes[0xf800] = 7;
    b.run(1023);
    assert(b.link.rx[0] == 7 && b.link.instructions == 1024 && b.link.responses == 2);
}

static unsigned convert(Bench &b, uint8_t start)
{
    b.cpu.sfr[0xf1] = start;
    b.run();
    return b.cpu.sfr[0xb1] << 2 | b.cpu.sfr[0xb2] >> 6;
}

static void converter()
{
    Bench b({0x80, 0xfe});
#ifdef LUMO_SX7A_488
    assert(convert(b, 2) == 0 && !b.link.adc_samples);
    assert(convert(b, 8 | 2) == 1023 && b.link.adc_samples == 1);
    /* Without a change of the register the result stays. */
    b.link.keypad = SX7_KEY_POWER;
    assert(convert(b, 8 | 2) == 1023);
    assert(convert(b, 8 | 3) == 1023 && convert(b, 8 | 2) == 0);
    b.link.keypad = SX7_KEY_INPUT | SX7_KEY_VOL_DOWN;
    assert(convert(b, 8 | 3) == 610 && convert(b, 8 | 2) == 250);
    b.link.keypad = SX7_KEY_VOL_UP | SX7_KEY_VOL_DOWN;
    assert(convert(b, 8 | 3) == 350 && b.link.adc_samples == 6);
#else
    /* Every conversion needs its own start. Channel 3 is the supply. */
    assert(convert(b, 3) == 0 && !b.link.adc_samples);
    assert(convert(b, 8 | 3) == 540 && convert(b, 8 | 2) == 540 && b.link.adc_samples == 1);
    assert(convert(b, 2) == 540 && convert(b, 8 | 2) == 0 && b.link.adc_samples == 2);
#endif
}

#ifdef LUMO_SX7A_488
/* The program counts the falling edges of one remote frame on INT0. */
static void infrared()
{
    /* SETB IT0, MOV IE,#81h, SJMP $. At the vector INC 30h, RETI */
    Bench b({0x80, 0x04, 0, 0x05, 0x30, 0x32, 0xd2, 0x88, 0x75, 0xa8, 0x81, 0x80, 0xfe});
    b.run(1000);
    b.link.ir_request = 0x500 | 0x09;
    while (b.link.ir_complete != b.link.ir_request) {
        b.run(256);
        assert(b.cpu.ticks < 144000000u);
    }
    assert(b.cpu.iram[0x30] == 34);  /* leader, 32 bits and the stop pulse */
    assert(b.cpu.level(SX7C52::P3) & 4);
    /* An idle program wakes up for it and falls asleep again. */
    Bench i({0x80, 0x04, 0, 0x05, 0x30, 0x32, 0xd2, 0x88, 0x75, 0xa8, 0x81, 0x43, 0x87, 0x01, 0x80, 0xfb});
    i.run(100);
    const uint32_t instructions = i.link.instructions;
    i.link.ir_request = 0x600 | 0x09;
    while (i.link.ir_complete != i.link.ir_request) {
        i.run(1024);
        assert(i.cpu.ticks < 288000000u);
    }
    assert(i.cpu.iram[0x30] == 34 && i.cpu.idle);
    assert(i.link.instructions - instructions < 200);
}

/* Port 3.7 is the main board's supply, bit 6 of SFR 0xcf releases its reset. */
static void supply()
{
    Bench b({0x80, 0xfe});
    b.cpu.sfr[0xcf] = 0x40;
    b.run(10);
    assert(!b.link.power_offs && !b.link.releases);
    b.cpu.sfr[SX7C52::P3] = 0x7f;
    b.run();
    assert(b.link.power_offs == 1 && b.link.power.stop_signal == SX7C52Power::SUPPLY_FELL);
    assert(b.link.power.stopped_at == 10 * 24);
    b.cpu.sfr[SX7C52::P3] = 0xff;
    b.run(100000);
    b.cpu.sfr[0xcf] = 0;
    b.run(100);
    b.cpu.sfr[0xcf] = 0x40;
    b.run(199999);
    assert(!b.link.releases);
    b.run();
    assert(b.link.releases == 1 && b.link.power_offs == 1);
}

static void watchdog()
{
    static const uint8_t request[] = {0x11, 8, 0xff, 0x15, 5, 25};
    Bench b({0x80, 0xfe});
    memcpy(b.link.tx, request, sizeof(request));
    b.run(20);
    b.link.control = 8;
    b.run();
    assert(b.link.watchdog_requests == 1 && b.link.power.watchdog_at == 20 * 24);
    /* The edge that acknowledges a reply does not repeat it. */
    b.link.control = 8 | 16;
    b.run();
    assert(b.link.watchdog_requests == 1);
    b.link.control = 16;
    b.run();
    assert(b.link.watchdog_requests == 2);
}
#endif

int main()
{
    mailbox();
    replies();
    converter();
#ifdef LUMO_SX7A_488
    infrared();
    supply();
    watchdog();
#endif
}
