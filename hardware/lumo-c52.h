/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The 8052 of the SX7 standby controllers: instruction set, 256 bytes of
 * internal RAM, Timers 0 to 2, the serial transmitter and the interrupts.
 *
 * step() executes one instruction, or one machine cycle in idle mode, and
 * then accepts at most one interrupt. Between two steps lumo-8052.h connects
 * the rest of the chip: it reads and writes the arrays below directly and
 * sets the outside levels of the ports with drive(). The core allocates
 * nothing, starts no thread and knows no host time.
 *
 * Instructions take the machine cycles of Intel's MCS-51 data sheets. How
 * long they take on the real controllers is not known. Accepting an
 * interrupt takes one cycle here. Nothing is connected to the serial
 * receiver or to the pins T0, T1, T2 and T2EX, so a timer that is set to
 * count them stands still. Power-down and the reserved opcode end the
 * program, because no known controller program uses either.
 *
 * Port 0 and the ninth interrupt follow the M60-D1's controller, whose
 * program drives and samples the HDMI-CEC wire by itself. */
#ifndef LUMO_C52_H
#define LUMO_C52_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Level of each port 0 pin as the program reads it. Pin 7 is the
 * HDMI-CEC wire, which the program drives and samples in software. Bit 7
 * of SFR 0xd2 enables that pin's driver. To look for an acknowledgement
 * the program pulls the wire low, clears the enable and reads the pin,
 * so a released pin follows the bus and not the level it last drove.
 * pins holds the outside levels. On the wire that is what the virtual
 * devices of lumo-cec.h leave of it. The outside levels of the other pins
 * while released are not known. They read as latch and pin, like the
 * other ports. */
static inline unsigned sx7a_c52_port0(unsigned latch, unsigned pins, unsigned enable)
{
    return (latch | (~enable & 0x80u)) & pins & 0xffu;
}

/* Whether the program itself pulls the CEC wire low. A pin that it drives
 * high counts as released, because the wire is open drain for the others. */
static inline bool sx7a_c52_pulls(unsigned latch, unsigned enable)
{
    return ~latch & enable & 0x80u;
}

/* The CEC wire's own interrupt, vector 0x4b. Bit 3 of SFR 0xe8 enables it
 * and bit 7 of SFR 0xf3 selects the wire's level that requests it: set for
 * low, clear for high. The program waits for one edge after the other by
 * inverting that bit at the end of its handler, which also ends the request
 * here. A request by level is an assumption. The part could latch edges
 * instead, but the program clears no such latch. */
static inline bool sx7a_c52_wire_request(unsigned enable, unsigned select, unsigned port0)
{
    return (enable & 0x08u) && ((select ^ port0) & 0x80u);
}

struct SX7C52 {
    /* Direct addresses of the registers that the core itself uses. */
    enum : uint8_t {
        P0 = 0x80, SP = 0x81, DPL = 0x82, DPH = 0x83, PCON = 0x87, TCON = 0x88, TMOD = 0x89,
        TL0 = 0x8a, TL1 = 0x8b, TH0 = 0x8c, TH1 = 0x8d, P1 = 0x90, SCON = 0x98, SBUF = 0x99,
        P2 = 0xa0, IE = 0xa8, P3 = 0xb0, IP = 0xb8, T2CON = 0xc8, RCAP2L = 0xca, RCAP2H = 0xcb,
        TL2 = 0xcc, TH2 = 0xcd, PSW = 0xd0, ACC = 0xe0, B = 0xf0,
    };
    enum : unsigned { CLOCKS = 12 };  /* ticks per machine cycle */

    uint8_t rom[0x10000], iram[0x100];
    struct Ram {
        uint8_t bytes[0x10000];
        uint8_t get(unsigned at) const { return bytes[at & 0xffff]; }
        void set(unsigned at, uint8_t value) { bytes[at & 0xffff] = value; }
    } xram;
    /* Indexed by direct address, so the lower half is unused. Ports hold
     * their latches. PSW lacks its parity bit, see psw(). */
    uint8_t sfr[0x100];
    uint8_t outside[4];  /* levels that others leave on the pins of ports 0 to 3 */
    uint64_t ticks;
    uint16_t pc;
    bool idle;

private:
    bool shielded;      /* no interrupt directly after this instruction */
    uint8_t serving;    /* bit 0: a handler of low priority runs, bit 1: of high priority */
    uint8_t bits;       /* left to send, counting the start and stop bits */
    unsigned divided;   /* baud clock since the last bit */

public:
    SX7C52() { memset(static_cast<void *>(this), 0, sizeof(*this)); reset(); }

    /* The program and the RAM contents stay. */
    void reset()
    {
        memset(sfr, 0, sizeof(sfr));
        memset(outside, 0xff, sizeof(outside));
        sfr[P0] = sfr[P1] = sfr[P2] = sfr[P3] = 0xff;
        sfr[SP] = 7;
        ticks = pc = serving = bits = divided = 0;
        idle = shielded = false;
    }

    uint8_t psw() const { return sfr[PSW] | __builtin_parity(sfr[ACC]); }

    /* Levels on the pins of a port as the program reads them. */
    uint8_t level(uint8_t port) const
    {
        uint8_t pins = outside[(port >> 4) & 3];
#ifdef LUMO_SX7A_488
        if (port == P0) {
            return sx7a_c52_port0(sfr[P0], pins, sfr[0xd2]);
        }
#endif
        return sfr[port] & pins;
    }

    /* Set what others drive on a port. An edge can request an interrupt. */
    void drive(uint8_t port, uint8_t pins)
    {
        uint8_t before = level(port);
        outside[(port >> 4) & 3] = pins;
        edges(port, before);
    }

    void step()
    {
        if (idle) {
            pass(1);
        } else {
            shielded = false;
            pass(execute());
        }
        if (!shielded) {
            interrupt();
        }
        shielded = false;
        idle = sfr[PCON] & 1;
    }

private:
    [[noreturn]] void refuse(const char *what) const
    {
        fprintf(stderr, "Controller program: %s at %04x\n", what, pc);
        exit(1);
    }

    /* ---- Memory ---- */

    uint8_t fetch() { return rom[pc++]; }
    uint16_t dptr() const { return sfr[DPH] << 8 | sfr[DPL]; }
    void dptr(uint16_t value) { sfr[DPH] = value >> 8; sfr[DPL] = value; }
    uint16_t paged(uint8_t low) const { return level(P2) << 8 | low; }
    void push(uint8_t value) { iram[++sfr[SP]] = value; }
    uint8_t pop() { return iram[sfr[SP]--]; }

    /* What an instruction modifies: the latch of a port, never its pins.
     * SBUF reads as the empty receiver and not as the byte last sent. */
    uint8_t latch(uint8_t at) const
    {
        return at < 0x80 ? iram[at] : at == PSW ? psw() : at == SBUF ? 0 : sfr[at];
    }

    uint8_t load(uint8_t at) const
    {
        switch (at) {
        case P0: case P1: case P2: case P3: return level(at);
        default: return latch(at);
        }
    }

    void store(uint8_t at, uint8_t value)
    {
        if (at < 0x80) {
            iram[at] = value;
            return;
        }
        uint8_t before = at == P3 ? level(P3) : 0;
        sfr[at] = value;
        switch (at) {
        case PSW: sfr[PSW] &= ~1; break;
        case P3: edges(P3, before); break;
        case IE: case IP: shielded = true; break;
        case PCON:
            if (value & 2) {
                refuse("power-down");
            }
            break;
        case SBUF:
            bits = sfr[SCON] >> 6 == 0 ? 8 : sfr[SCON] >> 6 == 1 ? 10 : 11;
            divided = 0;
            break;
        }
    }

    /* Bits 0x00 to 0x7f lie in internal RAM from 0x20 on, the others in
     * the registers whose address ends in 0 or 8. */
    static uint8_t home(uint8_t bit) { return bit < 0x80 ? 0x20 + (bit >> 3) : bit & 0xf8; }
    bool bit(uint8_t at) const { return load(home(at)) >> (at & 7) & 1; }
    bool latched(uint8_t at) const { return latch(home(at)) >> (at & 7) & 1; }
    void bit(uint8_t at, bool on)
    {
        uint8_t byte = latch(home(at)), mask = 1 << (at & 7);
        store(home(at), on ? byte | mask : byte & ~mask);
    }

    /* ---- Arithmetic. Flags in PSW: 7 carry, 6 half carry, 2 overflow ---- */

    bool carry() const { return sfr[PSW] >> 7; }
    void carry(bool on) { sfr[PSW] = (sfr[PSW] & 0x7f) | on << 7; }

    void flags(unsigned result, unsigned half, unsigned overflow)
    {
        sfr[PSW] = (sfr[PSW] & 0x3b) | (result >> 1 & 0x80) | (half << 2 & 0x40) | (overflow >> 5 & 4);
    }

    void add(uint8_t value, bool in)
    {
        unsigned a = sfr[ACC], sum = a + value + in;
        flags(sum, a ^ value ^ sum, ~(a ^ value) & (a ^ sum) & 0x80);
        sfr[ACC] = sum;
    }

    void subtract(uint8_t value)
    {
        unsigned a = sfr[ACC], rest = a - value - carry();
        flags(rest & 0x1ff, a ^ value ^ rest, (a ^ value) & (a ^ rest) & 0x80);
        sfr[ACC] = rest;
    }

    void adjust()
    {
        unsigned a = sfr[ACC];
        if ((a & 15) > 9 || sfr[PSW] & 0x40) {
            a += 6;
        }
        if (a > 0x9f || carry()) {
            a += 0x60;
        }
        if (a > 0xff) {
            carry(true);
        }
        sfr[ACC] = a;
    }

    void divide()
    {
        uint8_t a = sfr[ACC], b = sfr[B];
        sfr[PSW] &= 0x7b;
        if (b) {
            sfr[ACC] = a / b;
            sfr[B] = a % b;
        } else {
            sfr[PSW] |= 4;
        }
    }

    void multiply()
    {
        unsigned product = sfr[ACC] * sfr[B];
        sfr[ACC] = product;
        sfr[B] = product >> 8;
        sfr[PSW] = (sfr[PSW] & 0x7b) | (product > 0xff ? 4 : 0);
    }

    /* ---- Jumps ---- */

    void branch(bool taken)
    {
        int8_t distance = fetch();
        if (taken) {
            pc += distance;
        }
    }

    void compare(uint8_t left, uint8_t right)
    {
        carry(left < right);
        branch(left != right);
    }

    void call(uint16_t to)
    {
        push(pc);
        push(pc >> 8);
        pc = to;
    }

    void leave()
    {
        pc = pop() << 8;
        pc |= pop();
    }

    /* Executes the instruction at pc and returns its machine cycles. */
    unsigned execute()
    {
        const uint8_t op = fetch();
        uint8_t *const r = iram + (sfr[PSW] & 0x18);  /* R0 to R7 of the selected bank */
        uint8_t &a = sfr[ACC], &n = r[op & 7], &at_ri = iram[r[op & 1]];
        uint8_t x;
        switch (op) {
        case 0x00: return 1;                                                   /* NOP */
        case 0x01: case 0x21: case 0x41: case 0x61:                            /* AJMP */
        case 0x81: case 0xa1: case 0xc1: case 0xe1:
            x = fetch();
            pc = (pc & 0xf800) | (op & 0xe0) << 3 | x;
            return 2;
        case 0x11: case 0x31: case 0x51: case 0x71:                            /* ACALL */
        case 0x91: case 0xb1: case 0xd1: case 0xf1:
            x = fetch();
            call((pc & 0xf800) | (op & 0xe0) << 3 | x);
            return 2;
        case 0x02: x = fetch(); pc = x << 8 | rom[pc]; return 2;               /* LJMP */
        case 0x12: {                                                           /* LCALL */
            uint16_t to = fetch() << 8;
            to |= fetch();
            call(to);
            return 2;
        }
        case 0x22: leave(); return 2;                                          /* RET */
        case 0x32:                                                             /* RETI */
            leave();
            serving &= serving >> 1;
            shielded = true;
            return 2;
        case 0x73: pc = dptr() + a; return 2;                                  /* JMP @A+DPTR */
        case 0x80: branch(true); return 2;                                     /* SJMP */

        case 0x10:                                                             /* JBC bit */
            x = fetch();
            if (latched(x)) {
                bit(x, false);
                branch(true);
            } else {
                branch(false);
            }
            return 2;
        case 0x20: x = fetch(); branch(bit(x)); return 2;                      /* JB */
        case 0x30: x = fetch(); branch(!bit(x)); return 2;                     /* JNB */
        case 0x40: branch(carry()); return 2;                                  /* JC */
        case 0x50: branch(!carry()); return 2;                                 /* JNC */
        case 0x60: branch(!a); return 2;                                       /* JZ */
        case 0x70: branch(a); return 2;                                        /* JNZ */
        case 0xb4: compare(a, fetch()); return 2;                              /* CJNE */
        case 0xb5: compare(a, load(fetch())); return 2;
        case 0xb6: case 0xb7: compare(at_ri, fetch()); return 2;
        case 0xb8 ... 0xbf: compare(n, fetch()); return 2;
        case 0xd5: {                                                           /* DJNZ */
            uint8_t at = fetch();
            x = latch(at) - 1;
            store(at, x);
            branch(x);
            return 2;
        }
        case 0xd8 ... 0xdf: branch(--n); return 2;

        case 0x03: a = a >> 1 | a << 7; return 1;                              /* RR A */
        case 0x23: a = a << 1 | a >> 7; return 1;                              /* RL A */
        case 0x13: x = a; a = x >> 1 | carry() << 7; carry(x & 1); return 1;   /* RRC A */
        case 0x33: x = a; a = x << 1 | carry(); carry(x >> 7); return 1;       /* RLC A */
        case 0xc4: a = a << 4 | a >> 4; return 1;                              /* SWAP A */
        case 0xd4: adjust(); return 1;                                         /* DA A */
        case 0xe4: a = 0; return 1;                                            /* CLR A */
        case 0xf4: a = ~a; return 1;                                           /* CPL A */
        case 0x84: divide(); return 4;                                         /* DIV AB */
        case 0xa4: multiply(); return 4;                                       /* MUL AB */

        case 0x04: a++; return 1;                                              /* INC */
        case 0x05: x = fetch(); store(x, latch(x) + 1); return 1;
        case 0x06: case 0x07: at_ri++; return 1;
        case 0x08 ... 0x0f: n++; return 1;
        case 0x14: a--; return 1;                                              /* DEC */
        case 0x15: x = fetch(); store(x, latch(x) - 1); return 1;
        case 0x16: case 0x17: at_ri--; return 1;
        case 0x18 ... 0x1f: n--; return 1;
        case 0xa3: dptr(dptr() + 1); return 2;

        case 0x24: add(fetch(), false); return 1;                              /* ADD */
        case 0x25: add(load(fetch()), false); return 1;
        case 0x26: case 0x27: add(at_ri, false); return 1;
        case 0x28 ... 0x2f: add(n, false); return 1;
        case 0x34: add(fetch(), carry()); return 1;                            /* ADDC */
        case 0x35: add(load(fetch()), carry()); return 1;
        case 0x36: case 0x37: add(at_ri, carry()); return 1;
        case 0x38 ... 0x3f: add(n, carry()); return 1;
        case 0x94: subtract(fetch()); return 1;                                /* SUBB */
        case 0x95: subtract(load(fetch())); return 1;
        case 0x96: case 0x97: subtract(at_ri); return 1;
        case 0x98 ... 0x9f: subtract(n); return 1;

        case 0x42: x = fetch(); store(x, latch(x) | a); return 1;              /* ORL */
        case 0x43: x = fetch(); store(x, latch(x) | fetch()); return 2;
        case 0x44: a |= fetch(); return 1;
        case 0x45: a |= load(fetch()); return 1;
        case 0x46: case 0x47: a |= at_ri; return 1;
        case 0x48 ... 0x4f: a |= n; return 1;
        case 0x52: x = fetch(); store(x, latch(x) & a); return 1;              /* ANL */
        case 0x53: x = fetch(); store(x, latch(x) & fetch()); return 2;
        case 0x54: a &= fetch(); return 1;
        case 0x55: a &= load(fetch()); return 1;
        case 0x56: case 0x57: a &= at_ri; return 1;
        case 0x58 ... 0x5f: a &= n; return 1;
        case 0x62: x = fetch(); store(x, latch(x) ^ a); return 1;              /* XRL */
        case 0x63: x = fetch(); store(x, latch(x) ^ fetch()); return 2;
        case 0x64: a ^= fetch(); return 1;
        case 0x65: a ^= load(fetch()); return 1;
        case 0x66: case 0x67: a ^= at_ri; return 1;
        case 0x68 ... 0x6f: a ^= n; return 1;

        case 0x74: a = fetch(); return 1;                                      /* MOV A, */
        case 0xe5: a = load(fetch()); return 1;
        case 0xe6: case 0xe7: a = at_ri; return 1;
        case 0xe8 ... 0xef: a = n; return 1;
        case 0x76: case 0x77: at_ri = fetch(); return 1;                       /* MOV @Ri, */
        case 0xa6: case 0xa7: at_ri = load(fetch()); return 2;
        case 0xf6: case 0xf7: at_ri = a; return 1;
        case 0x78 ... 0x7f: n = fetch(); return 1;                             /* MOV Rn, */
        case 0xa8 ... 0xaf: n = load(fetch()); return 2;
        case 0xf8 ... 0xff: n = a; return 1;
        case 0x75: x = fetch(); store(x, fetch()); return 2;                   /* MOV direct, */
        case 0x85: x = load(fetch()); store(fetch(), x); return 2;
        case 0x86: case 0x87: store(fetch(), at_ri); return 2;
        case 0x88 ... 0x8f: store(fetch(), n); return 2;
        case 0xf5: store(fetch(), a); return 1;
        case 0x90: x = fetch(); dptr(x << 8 | rom[pc]); pc++; return 2;        /* MOV DPTR, */
        case 0x83: a = rom[uint16_t(pc + a)]; return 2;                        /* MOVC */
        case 0x93: a = rom[uint16_t(dptr() + a)]; return 2;
        case 0xe0: a = xram.get(dptr()); return 2;                             /* MOVX */
        case 0xe2: case 0xe3: a = xram.get(paged(r[op & 1])); return 2;
        case 0xf0: xram.set(dptr(), a); return 2;
        case 0xf2: case 0xf3: xram.set(paged(r[op & 1]), a); return 2;
        case 0xc0: push(load(fetch())); return 2;                              /* PUSH */
        case 0xd0: x = pop(); store(fetch(), x); return 2;                     /* POP */
        case 0xc5: {                                                           /* XCH */
            uint8_t at = fetch();
            x = a;
            a = load(at);
            store(at, x);
            return 1;
        }
        case 0xc6: case 0xc7: x = a; a = at_ri; at_ri = x; return 1;
        case 0xc8 ... 0xcf: x = a; a = n; n = x; return 1;
        case 0xd6: case 0xd7:                                                  /* XCHD */
            x = at_ri;
            at_ri = (x & 0xf0) | (a & 15);
            a = (a & 0xf0) | (x & 15);
            return 1;

        case 0xc2: bit(fetch(), false); return 1;                              /* CLR, SETB, CPL */
        case 0xc3: carry(false); return 1;
        case 0xd2: bit(fetch(), true); return 1;
        case 0xd3: carry(true); return 1;
        case 0xb2: x = fetch(); bit(x, !latched(x)); return 1;
        case 0xb3: carry(!carry()); return 1;
        case 0x72: x = bit(fetch()); carry(carry() | x); return 2;             /* ORL C, */
        case 0xa0: x = !bit(fetch()); carry(carry() | x); return 2;
        case 0x82: x = bit(fetch()); carry(carry() & x); return 2;             /* ANL C, */
        case 0xb0: x = !bit(fetch()); carry(carry() & x); return 2;
        case 0x92: bit(fetch(), carry()); return 2;                            /* MOV bit,C */
        case 0xa2: carry(bit(fetch())); return 1;                              /* MOV C,bit */

        default: pc--; refuse("reserved opcode");
        }
    }

    /* ---- Timers and serial transmitter ---- */

    /* Let machine cycles pass. Within one cycle Timer 2 counts after the
     * transmitter, which matters only while it sends. */
    void pass(unsigned cycles)
    {
        ticks += CLOCKS * cycles;
        while (bits && cycles) {
            advance(1);
            cycles--;
        }
        if (cycles) {
            advance(cycles);
        }
    }

    void advance(unsigned cycles)
    {
        const uint8_t run = sfr[TCON];
        const bool split = (sfr[TMOD] & 3) == 3;  /* Timer 0 as two of 8 bits */
        bool overflow = false;
        if (run & 0x10 && timer(0, cycles)) {
            sfr[TCON] |= 0x20;
        }
        if (split) {
            /* TH0 has Timer 1's switch and flag. Timer 1 runs without them. */
            if (run & 0x40) {
                unsigned value = sfr[TH0] + cycles;
                sfr[TH0] = value;
                sfr[TCON] |= value > 0xff ? 0x80 : 0;
            }
            overflow = timer(1, cycles);
        } else if (run & 0x40 && timer(1, cycles)) {
            sfr[TCON] |= 0x80;
            overflow = true;
        }
        if (bits) {
            send(overflow);
        }
        /* An external interrupt by level follows its pin. */
        if ((run & 5) != 5) {
            uint8_t p3 = level(P3), low = (~p3 >> 1 & 2) | (~p3 & 8), by_level = ~run << 1 & 10;
            sfr[TCON] = (sfr[TCON] & ~by_level) | (low & by_level);
        }
        if ((sfr[T2CON] & 6) == 4) {
            timer2(cycles);
        }
    }

    /* Timers 0 and 1 count machine cycles. Tells whether one overflowed. */
    bool timer(unsigned which, unsigned cycles)
    {
        uint8_t &low = sfr[TL0 + which], &high = sfr[TH0 + which];
        const unsigned mode = sfr[TMOD] >> 4 * which;
        if (mode & 4 || (mode & 8 && !(level(P3) & 4 << which))) {
            return false;
        }
        unsigned value;
        switch (mode & 3) {
        case 0:
            value = (high << 5 | (low & 31)) + cycles;
            low = value & 31;
            high = value >> 5;
            return value >> 13;
        case 1:
            value = (high << 8 | low) + cycles;
            low = value;
            high = value >> 8;
            return value >> 16;
        case 2:
            value = low + cycles;
            if (value <= 0xff) {
                low = value;
                return false;
            }
            do {
                value += high - 0x100;  /* near 0xff it reloads again */
            } while (value > 0xff);
            low = value;
            return true;
        default:
            if (which) {
                return false;
            }
            value = low + cycles;
            low = value;
            return value > 0xff;
        }
    }

    /* Timer 2 counts machine cycles, or six per cycle for the baud rate. */
    void timer2(unsigned cycles)
    {
        const uint8_t control = sfr[T2CON];
        const bool baud = control & 0x30;
        const unsigned reload = sfr[RCAP2H] << 8 | sfr[RCAP2L];
        unsigned value = (sfr[TH2] << 8 | sfr[TL2]) + (baud ? 6 * cycles : cycles);
        while (value > 0xffff) {
            value -= 0x10000;
            if (baud) {
                value += reload;
                divided += sfr[SCON] >> 6 & control >> 4 & 1;
            } else {
                value += control & 1 ? 0 : reload;
                sfr[T2CON] |= 0x80;
            }
        }
        sfr[TL2] = value;
        sfr[TH2] = value >> 8;
    }

    /* One machine cycle of the transmitter. overflow is Timer 1's. Timer 2
     * counts for the next cycle. */
    void send(bool overflow)
    {
        const unsigned mode = sfr[SCON] >> 6;
        const bool fast = sfr[PCON] & 0x80;
        const bool timed = mode & 1, second = sfr[T2CON] & 0x10;
        if (timed && !second) {
            divided += overflow;
        }
        const unsigned clocks = mode == 0 ? unsigned(CLOCKS) : timed && second ? 16
                              : (timed ? 16 : 32) << (fast ? 0 : 1);
        if (divided >= clocks) {
            divided -= clocks;
            if (!--bits) {
                sfr[SCON] |= 2;
            }
        }
        if (!timed) {
            divided += CLOCKS;
        }
    }

    /* ---- Interrupts ---- */

    void edges(uint8_t port, uint8_t before)
    {
        if (port == P3) {
            uint8_t fell = before & ~level(P3);
            sfr[TCON] |= (fell & 4 && sfr[TCON] & 1 ? 2 : 0) | (fell & 8 && sfr[TCON] & 4 ? 8 : 0);
        }
    }

    void interrupt()
    {
        const uint8_t enabled = sfr[IE];
        if (!(enabled & 0x80) || serving & 2) {
            return;
        }
        /* One bit for each source, in the order of IE, IP and polling. */
        const uint8_t t = sfr[TCON];
        unsigned waiting = (t >> 1 & 1) | (t >> 4 & 2) | (t >> 1 & 4) | (t >> 4 & 8) |
                           (sfr[SCON] & 3 ? 16 : 0) | (sfr[T2CON] & 0xc0 ? 32 : 0);
        waiting &= enabled;
        unsigned urgent = sfr[IP] & 0x3f;
#ifdef LUMO_SX7A_488
        /* The CEC wire is polled last. That it shares its priority bit with
         * Timer 1 is an assumption. The program raises that bit and uses
         * both for CEC. */
        enum { WIRE = 9 };
        if (sfr[0xe8] & 8 && sx7a_c52_wire_request(sfr[0xe8], sfr[0xf3], level(P0))) {
            waiting |= 1u << WIRE;
        }
        urgent |= (urgent >> 3 & 1) << WIRE;
#endif
        if (waiting) {
            const unsigned first = waiting & urgent ? waiting & urgent : serving ? 0 : waiting;
            if (first) {
                accept(__builtin_ctz(first), waiting & urgent);
            }
        }
    }

    void accept(unsigned source, bool urgent)
    {
        static const uint8_t flag[] = {2, 0x20, 8, 0x80};  /* the others stay for the program */
        if (source < 4) {
            sfr[TCON] &= ~flag[source];
        }
        sfr[PCON] &= ~1;
        serving |= urgent ? 2 : 1;
        pass(1);
        call(source * 8 + 3);
    }
};

#endif
