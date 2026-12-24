/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The 8052 core of hardware/lumo-c52.h against the MCS-51 data sheets.
 *
 * The expected lengths and cycles are typed in from the data sheet's opcode
 * table and the arithmetic is worked out here with plain integers, so that
 * no check repeats the core's own code. Small programs in machine code cover
 * addressing, timers, the serial transmitter and interrupts. The board around
 * the core is the subject of tests/sx7_controller.cpp. */
#include <cassert>
#include <initializer_list>
#include <memory>
#include "../hardware/lumo-c52.h"

typedef SX7C52 C;

/* A core with a program at address 0 and a clean state. */
struct Bench {
    std::unique_ptr<SX7C52> core{new SX7C52};
    SX7C52 &c = *core;

    explicit Bench(std::initializer_list<uint8_t> program = {}) { put(0, program); }

    void put(unsigned at, std::initializer_list<uint8_t> code)
    {
        for (uint8_t byte : code) {
            c.rom[at++] = byte;
        }
    }

    /* Returns the machine cycles that the steps took. */
    unsigned run(unsigned steps = 1)
    {
        const uint64_t before = c.ticks;
        while (steps--) {
            c.step();
        }
        return (c.ticks - before) / 12;
    }
};

/* One string per low digit of the opcode. 6 stands for 6 and 7, 8 for 8 to f.
 * The position in the string is the high digit. */
static const char *const CYCLES[] = {
    "1222222222222222", "2222222222222222", "2222111222111122", "1111222222211122",
    "1111111141421111", "1111111221-21211", "1111111121221111", "", "1111111121221211",
};
static const char *const LENGTH[] = {
    "1333222223222211", "2222222222222222", "3311222222222211", "1111333111111111",
    "1122222212131111", "2222222332-32322", "1111111221231111", "", "1111111221231211",
};

static void table()
{
    for (unsigned op = 0; op < 256; ++op) {
        const unsigned low = op & 15, column = low < 6 ? low : low < 8 ? 6 : 8;
        const char cycles = CYCLES[column][op >> 4], length = LENGTH[column][op >> 4];
        if (cycles == '-') {
            continue;  /* reserved, ends the program */
        }
        /* The last byte is 0, so a branch goes to the next instruction. */
        Bench b;
        b.c.rom[0x1234] = op;
        b.c.rom[0x1235] = length == '3' ? 0x30 : 0;
        b.c.pc = 0x1234;
        b.c.sfr[C::SP] = 0x40;
        assert(b.run() == unsigned(cycles - '0'));
        const bool jumps = low == 1 || op == 0x02 || op == 0x12 || op == 0x22 || op == 0x32 || op == 0x73;
        assert(jumps || b.c.pc == 0x1234 + length - '0');
    }
}

static bool flag(const SX7C52 &c, unsigned bit) { return c.psw() >> bit & 1; }

static void arithmetic()
{
    Bench b({0x35, 0x30, 0x95, 0x30, 0xa4, 0x84, 0xd4});
    SX7C52 &c = b.c;
    const auto start = [&](unsigned at, unsigned a, unsigned psw) {
        c.pc = at;
        c.sfr[C::ACC] = a;
        c.sfr[C::PSW] = psw;
        c.step();
        assert(flag(c, 0) == __builtin_parity(c.sfr[C::ACC]));
    };
    for (unsigned a = 0; a < 256; ++a) {
        for (unsigned v = 0; v < 256; ++v) {
            c.iram[0x30] = v;
            for (unsigned in = 0; in < 2; ++in) {
                start(0, a, in << 7);  /* ADDC A,30h */
                int sum = a + v + in, real = int8_t(a) + int8_t(v) + int(in);
                assert(c.sfr[C::ACC] == (sum & 255) && flag(c, 7) == (sum > 255));
                assert(flag(c, 6) == ((a & 15) + (v & 15) + in > 15));
                assert(flag(c, 2) == (real < -128 || real > 127));
                start(2, a, in << 7);  /* SUBB A,30h */
                int rest = int(a) - int(v) - int(in);
                real = int8_t(a) - int8_t(v) - int(in);
                assert(c.sfr[C::ACC] == (rest & 255) && flag(c, 7) == (rest < 0));
                assert(flag(c, 6) == (int(a & 15) - int(v & 15) - int(in) < 0));
                assert(flag(c, 2) == (real < -128 || real > 127));
            }
            c.sfr[C::B] = v;
            start(4, a, 0x84);  /* MUL AB */
            assert(c.sfr[C::B] * 256u + c.sfr[C::ACC] == a * v);
            assert(!flag(c, 7) && flag(c, 2) == (a * v > 255));
            c.sfr[C::B] = v;
            start(5, a, 0x84);  /* DIV AB */
            assert(!flag(c, 7) && flag(c, 2) == !v);
            assert(!v || (c.sfr[C::ACC] == a / v && c.sfr[C::B] == a % v));
        }
    }
    /* DA A after adding two packed decimals. */
    for (unsigned x = 0; x < 100; ++x) {
        for (unsigned y = 0; y < 100; ++y) {
            c.iram[0x30] = y / 10 << 4 | y % 10;
            start(0, x / 10 << 4 | x % 10, 0);
            start(6, c.sfr[C::ACC], c.sfr[C::PSW]);
            const unsigned sum = (x + y) % 100;
            assert(c.sfr[C::ACC] == (sum / 10 << 4 | sum % 10) && flag(c, 7) == (x + y > 99));
        }
    }
}

static void addressing()
{
    for (unsigned bank = 0; bank < 4; ++bank) {
        Bench b({0x7f, 0x5a});  /* MOV R7,#5ah */
        b.c.sfr[C::PSW] = bank << 3;
        b.run();
        assert(b.c.iram[8 * bank + 7] == 0x5a);
    }
    {
        /* R0 follows the bank, also after a bit instruction on RS0. */
        Bench b({0x78, 0x90, 0xd2, 0xd3, 0x78, 0xa0, 0x76, 0x5a, 0xf5, 0xa0, 0x08});
        b.run(4);
        assert(b.c.iram[0] == 0x90 && b.c.iram[8] == 0xa0);
        /* The upper half of internal RAM through R0, the registers directly. */
        assert(b.c.iram[0xa0] == 0x5a && b.c.sfr[C::P2] == 0xff);
        b.run(2);
        assert(b.c.sfr[C::P2] == 0 && b.c.iram[0xa0] == 0x5a && b.c.iram[8] == 0xa1);
    }
    {
        /* SETB 7fh, MOV C,7fh, CPL ACC.7, JBC ACC.7,+1 */
        Bench b({0xd2, 0x7f, 0xa2, 0x7f, 0xb2, 0xe7, 0x10, 0xe7, 0x01});
        b.run(3);
        assert(b.c.iram[0x2f] == 0x80 && flag(b.c, 7) && b.c.sfr[C::ACC] == 0x80);
        b.run();
        assert(!b.c.sfr[C::ACC] && b.c.pc == 10);
    }
    {
        /* A pin held low reads low, but what modifies the port sees the latch. */
        Bench b({0xe5, 0x90, 0x53, 0x90, 0xfe, 0xa2, 0x90});
        b.c.drive(C::P1, 0x0f);
        b.run(2);
        assert(b.c.sfr[C::ACC] == 0x0f && b.c.sfr[C::P1] == 0xfe && b.c.level(C::P1) == 0x0e);
        b.c.sfr[C::P1] = 0xff;
        b.c.drive(C::P1, 0xfe);
        b.run();
        assert(!flag(b.c, 7));
    }
    {
        /* SBUF holds what was sent for the wire only. DJNZ judges its result. */
        Bench b({0x75, 0x99, 0x55, 0xe5, 0x99, 0xd5, 0x99, 0x02});
        b.run(2);
        assert(b.c.sfr[C::SBUF] == 0x55 && !b.c.sfr[C::ACC]);
        b.run();
        assert(b.c.sfr[C::SBUF] == 0xff && b.c.pc == 10);
    }
    {
        /* MOVX with DPTR and with P2:R1, MOVC with both bases. */
        Bench b({0x90, 0xff, 0xff, 0x74, 0x11, 0xf0, 0xa3, 0xe0, 0x75, 0xa0, 0x12, 0x79, 0x34, 0xf3,
                 0x74, 0x02, 0x93, 0x74, 0x01, 0x83, 0x00, 0x77});
        b.c.xram.bytes[0] = 0x22;
        b.run(5);
        assert(b.c.xram.bytes[0xffff] == 0x11 && b.c.sfr[C::ACC] == 0x22);
        b.run(3);
        assert(b.c.xram.bytes[0x1234] == 0x22);
        b.run(2);
        assert(b.c.sfr[C::ACC] == 0xff);
        b.run(2);
        assert(b.c.sfr[C::ACC] == 0x77);
    }
}

static void jumps()
{
    /* CJNE A,#80h also compares: carry means less. */
    for (unsigned a : {0x7fu, 0x80u, 0x81u}) {
        Bench b({0xb4, 0x80, 0x10});
        b.c.sfr[C::ACC] = a;
        b.c.sfr[C::PSW] = a < 0x80 ? 0 : 0x80;
        b.run();
        assert(flag(b.c, 7) == (a < 0x80) && b.c.pc == (a == 0x80 ? 3 : 0x13));
    }
    /* ACALL and AJMP keep to the 2 KiB block of the next instruction. */
    Bench b;
    b.put(0x07fe, {0xf1, 0x12});
    b.put(0x0f12, {0x22});
    b.put(0x0800, {0x01, 0x00});
    b.c.pc = 0x07fe;
    b.c.sfr[C::SP] = 0xfe;
    b.run();
    assert(b.c.pc == 0x0f12 && b.c.iram[0xff] == 0x00 && b.c.iram[0x00] == 0x08 && !b.c.sfr[C::SP]);
    b.run(2);
    assert(b.c.pc == 0x0800 && b.c.sfr[C::SP] == 0xfe);
    /* JMP @A+DPTR and a relative jump wrap at 64 KiB. */
    b.c.sfr[C::DPH] = b.c.sfr[C::DPL] = 0xff;
    b.c.sfr[C::ACC] = 0x21;
    b.put(0x0800, {0x73});
    b.put(0x0020, {0x80, 0xd0});
    b.run(2);
    assert(b.c.pc == 0xfff2);
}

static void timers()
{
    /* Each mode of Timers 0 and 1, by the cycles until it overflows. */
    struct Mode { uint8_t mode, high, low; unsigned cycles; uint8_t left; };
    for (const Mode &m : {Mode{0, 0xff, 0x1d, 3, 0}, Mode{1, 0xff, 0xf0, 16, 0}, Mode{2, 0xf6, 0xfb, 5, 0xf6}}) {
        for (unsigned which = 0; which < 2; ++which) {
            Bench b;
            b.c.sfr[C::TMOD] = m.mode << 4 * which;
            b.c.sfr[C::TH0 + which] = m.high;
            b.c.sfr[C::TL0 + which] = m.low;
            b.run(8);
            assert(b.c.sfr[C::TL0 + which] == m.low);  /* switched off */
            b.c.sfr[C::TCON] = 0x10 << 2 * which;
            const uint8_t flag = 0x20 << 2 * which;
            b.run(m.cycles - 1);
            assert(!(b.c.sfr[C::TCON] & flag));
            b.run();
            assert(b.c.sfr[C::TCON] & flag && b.c.sfr[C::TL0 + which] == m.left);
        }
    }
    {
        /* The gate lets Timer 0 count only while INT0 is high. */
        Bench b;
        b.c.sfr[C::TMOD] = 9;
        b.c.sfr[C::TCON] = 0x10;
        b.c.drive(C::P3, 0xfb);
        b.run(9);
        assert(!b.c.sfr[C::TL0]);
        b.c.drive(C::P3, 0xff);
        b.run(9);
        assert(b.c.sfr[C::TL0] == 9);
    }
    {
        /* Mode 3 makes two timers of 8 bits. TH0 has Timer 1's switch. */
        Bench b;
        b.c.sfr[C::TMOD] = 0x13;
        b.c.sfr[C::TCON] = 0x40;
        b.c.sfr[C::TH0] = 0xfe;
        b.run(2);
        assert(b.c.sfr[C::TCON] == 0xc0 && !b.c.sfr[C::TL0] && b.c.sfr[C::TL1] == 2);
    }
    {
        /* A reload value of 0xff overflows with each of an instruction's cycles. */
        Bench b({0xa4});
        b.c.sfr[C::TMOD] = 2;
        b.c.sfr[C::TCON] = 0x10;
        b.c.sfr[C::TH0] = b.c.sfr[C::TL0] = 0xff;
        b.run();
        assert(b.c.sfr[C::TL0] == 0xff && b.c.sfr[C::TCON] & 0x20);
    }
    {
        /* Timer 2 reloads by itself, or runs on from 0 with CP/RL2 set. */
        for (unsigned capture = 0; capture < 2; ++capture) {
            Bench b;
            b.c.sfr[C::T2CON] = 4 | capture;
            b.c.sfr[C::RCAP2H] = 0x12;
            b.c.sfr[C::RCAP2L] = 0x34;
            b.c.sfr[C::TH2] = b.c.sfr[C::TL2] = 0xff;
            b.run();
            assert(b.c.sfr[C::T2CON] == (0x84 | capture));
            assert(b.c.sfr[C::TH2] * 256 + b.c.sfr[C::TL2] == (capture ? 0 : 0x1234));
        }
    }
}

/* Machine cycles from the write to SBUF until TI. */
static unsigned sent(uint8_t scon, uint8_t pcon, uint8_t t2con, uint8_t tmod)
{
    Bench b({0xf5, 0x99});
    b.c.sfr[C::SCON] = scon;
    b.c.sfr[C::PCON] = pcon;
    b.c.sfr[C::T2CON] = t2con;
    b.c.sfr[C::RCAP2H] = b.c.sfr[C::TH2] = 0xff;
    b.c.sfr[C::RCAP2L] = b.c.sfr[C::TL2] = 0xf4;  /* 12 counts, 2 cycles */
    b.c.sfr[C::TMOD] = tmod;
    b.c.sfr[C::TCON] = 0x40;
    b.c.sfr[C::TH1] = b.c.sfr[C::TL1] = 0xfe;  /* 2 cycles */
    b.run();
    unsigned cycles = 0;
    while (!(b.c.sfr[C::SCON] & 2)) {
        cycles += b.run();
        assert(cycles < 10000);
    }
    return cycles;
}

static void serial()
{
    /* Ten or eleven bits of 16 or 32 baud clocks, within one clock. */
    const auto near = [](unsigned cycles, unsigned expected) { return cycles + 3 > expected && cycles < expected + 3; };
    assert(near(sent(0x40, 0x00, 0x34, 0x20), 10 * 16 * 2));
    assert(near(sent(0xc0, 0x00, 0x34, 0x20), 11 * 16 * 2));
    assert(near(sent(0x40, 0x00, 0x00, 0x20), 10 * 32 * 2));
    assert(near(sent(0x40, 0x80, 0x00, 0x20), 10 * 16 * 2));
    /* Mode 2 divides the oscillator, whose clock is a twelfth of a cycle. */
    assert(near(sent(0x80, 0x00, 0x00, 0x20), 11 * 64 / 12));
    assert(near(sent(0x00, 0x00, 0x00, 0x20), 8));
}

/* Lets each source request alone, then checks its vector and its flag. */
static void vectors()
{
    struct Source { uint8_t enable, at, request, left; uint16_t vector; };
    for (const Source &s : {Source{0x01, C::TCON, 0x03, 0x01, 0x03}, Source{0x02, C::TCON, 0x20, 0x00, 0x0b},
                            Source{0x04, C::TCON, 0x0c, 0x04, 0x13}, Source{0x08, C::TCON, 0x80, 0x00, 0x1b},
                            Source{0x10, C::SCON, 0x01, 0x01, 0x23}, Source{0x10, C::SCON, 0x02, 0x02, 0x23},
                            Source{0x20, C::T2CON, 0x80, 0x80, 0x2b}, Source{0x20, C::T2CON, 0x40, 0x40, 0x2b}}) {
        for (unsigned enable : {0x80u | s.enable, 0x7fu, 0xffu & ~s.enable}) {
            Bench b;
            b.c.sfr[C::IE] = enable;
            b.c.sfr[s.at] = s.request;
            const unsigned cycles = b.run();
            if (enable == (0x80u | s.enable)) {
                assert(b.c.pc == s.vector && b.c.sfr[s.at] == s.left && cycles == 2);
                assert(b.c.sfr[C::SP] == 9 && b.c.iram[8] == 1 && !b.c.iram[9]);
            } else {
                assert(b.c.pc == 1 && b.c.sfr[s.at] == s.request && cycles == 1);
            }
        }
    }
}

static void priorities()
{
    {
        /* Timer 1 alone has high priority. It goes first, and nothing of low
         * priority interrupts it. RETI lets one instruction run before the next. */
        Bench b({0x00, 0x00, 0x00});
        b.put(0x0b, {0x32});
        b.put(0x1b, {0x00, 0x32});
        b.c.sfr[C::IE] = 0x8a;
        b.c.sfr[C::IP] = 0x08;
        b.c.sfr[C::TCON] = 0xa0;
        b.run();
        assert(b.c.pc == 0x1b);
        b.run();
        assert(b.c.pc == 0x1c);
        b.run();
        assert(b.c.pc == 1);
        b.run();
        assert(b.c.pc == 0x0b);
    }
    {
        /* High interrupts low. Afterwards low goes on. */
        Bench b;
        b.put(0x0b, {0x00, 0x00, 0x32});
        b.put(0x1b, {0x32});
        b.c.sfr[C::IE] = 0x8a;
        b.c.sfr[C::IP] = 0x08;
        b.c.sfr[C::TCON] = 0x20;
        b.run();
        assert(b.c.pc == 0x0b);
        b.c.sfr[C::TCON] |= 0xa0;
        b.run();
        assert(b.c.pc == 0x1b);
        b.run(2);
        assert(b.c.pc == 0x0d);
        b.run();
        assert(b.c.pc == 1);
    }
    {
        /* One instruction follows a write to IE, SETB EA included. */
        Bench b({0xd2, 0xaf, 0x00});
        b.c.sfr[C::IE] = 2;
        b.c.sfr[C::TCON] = 0x20;
        b.run();
        assert(b.c.pc == 2);
        b.run();
        assert(b.c.pc == 0x0b);
    }
}

static void external()
{
    {
        /* By edge a request stays until it is served. */
        Bench b;
        b.c.sfr[C::TCON] = 1;
        b.c.drive(C::P3, 0xfb);
        b.c.drive(C::P3, 0xff);
        assert(b.c.sfr[C::TCON] == 3);
        b.run(3);
        assert(b.c.sfr[C::TCON] == 3);
        /* The program itself can pull the pin as well. */
        b.c.sfr[C::TCON] = 1;
        b.put(3, {0xc2, 0xb2});
        b.run();
        assert(b.c.sfr[C::TCON] == 3);
    }
    {
        /* By level it lasts as long as the pin is low. */
        Bench b;
        b.c.drive(C::P3, 0xf7);
        b.run();
        assert(b.c.sfr[C::TCON] == 8);
        b.c.drive(C::P3, 0xff);
        b.run();
        assert(!b.c.sfr[C::TCON]);
    }
}

static void idling()
{
    /* ORL PCON,#1 stops the program, not the timers. The interrupt comes
     * before the next instruction and ends the idle mode. */
    Bench b({0x43, 0x87, 0x01, 0x04});
    b.put(0x0b, {0x32});
    b.c.sfr[C::IE] = 0x82;
    b.c.sfr[C::TMOD] = 1;
    b.c.sfr[C::TH0] = 0xff;
    b.c.sfr[C::TL0] = 0xf0;
    b.c.sfr[C::TCON] = 0x10;
    b.run();
    assert(b.c.idle && b.c.pc == 3);
    unsigned cycles = 2;
    while (b.c.idle) {
        cycles += b.run();
        assert(cycles < 100);
    }
    assert(b.c.pc == 0x0b && !(b.c.sfr[C::PCON] & 1) && !b.c.sfr[C::ACC] && cycles == 17);
    b.run(2);
    assert(b.c.sfr[C::ACC] == 1);
}

#ifdef LUMO_SX7A_488
/* The CEC wire's vector, its place behind the others and its priority. */
static void wire()
{
    Bench b;
    b.put(0x4b, {0x63, 0xf3, 0x80, 0x32});
    b.c.sfr[0xe8] = 8;
    b.c.sfr[0xf3] = 0x80;
    b.c.sfr[C::IE] = 0x82;
    b.run();
    assert(b.c.pc == 1);
    b.c.drive(C::P0, 0x7f);
    b.c.sfr[C::TCON] = 0x20;
    b.put(0x0b, {0x32});
    b.run();
    assert(b.c.pc == 0x0b);
    b.run(2);
    assert(b.c.pc == 0x4b);
    /* The handler asks for the other level, which ends the request. */
    b.run(4);
    assert(b.c.pc == 5);
    b.c.drive(C::P0, 0xff);
    b.run();
    assert(b.c.pc == 0x4b);
    /* With the priority bit it interrupts Timer 0's handler, else it waits. */
    for (unsigned urgent = 0; urgent < 2; ++urgent) {
        Bench t;
        t.c.sfr[0xe8] = 8;
        t.c.sfr[0xf3] = 0x80;
        t.c.sfr[C::IE] = 0x82;
        t.c.sfr[C::IP] = urgent << 3;
        t.c.sfr[C::TCON] = 0x20;
        t.run();
        assert(t.c.pc == 0x0b);
        t.c.drive(C::P0, 0x7f);
        t.run();
        assert(t.c.pc == (urgent ? 0x4b : 0x0c));
    }
}
#endif

int main()
{
    table();
    arithmetic();
    addressing();
    jumps();
    timers();
    serial();
    vectors();
    priorities();
    external();
    idling();
#ifdef LUMO_SX7A_488
    wire();
#endif
}
