/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The SX7 standby controller: the 8052 of lumo-c52.h with the rest of its
 * chip and the board around it.
 *
 * step() lets the hardware act and then executes one instruction. The main
 * processor's side is SX7Link: a pair of 16-byte mailboxes in external RAM,
 * control lines, and edges that request an interrupt there. The ADC reads
 * the supply on the comparison board and the two keypad ladders on the
 * M60-D1. lumo-lamp.h connects the panel bus. On the M60-D1 the controller
 * also has the infrared receiver (lumo-ir.h), the HDMI-CEC wire
 * (lumo-cec.h) and the EDID memories (lumo-ddc.h), and lumo-power.h records
 * how its program switches the main board.
 *
 * Everything runs on the controller's own clock, cpu.ticks. The caller
 * loads the program into cpu.rom, owns the shared memory, and decides how
 * fast that clock passes for the host. See native/controller.cpp. */
#ifndef LUMO_8052_H
#define LUMO_8052_H

#include "lumo-link.h"
#include "lumo-c52.h"
#include "lumo-lamp.h"
#ifdef LUMO_SX7A_488
#include "lumo-cec.h"
#include "lumo-ddc.h"
#include "lumo-ir.h"
#include "lumo-power.h"
#endif

class SX7Controller {
public:
    SX7C52 cpu;

    /* panel is the byte window of the display processor's panel port. Only
     * the M60-D1 has it. */
    explicit SX7Controller(SX7Link *shared, uint8_t *panel = nullptr) : link(shared), port(panel) {}

    /* One instruction, or one machine cycle while the program idles. */
    void step()
    {
        ++count;
#ifdef LUMO_SX7A_488
        instructions += !cpu.idle;
        receivers();
#else
        ++instructions;
#endif
        if (cpu.xram.bytes[0xf01c] & 7) {
#ifdef LUMO_SX7A_488
            lamp_cycle(&cpu.xram, link, port);
#else
            lamp_cycle(&cpu.xram, link);
#endif
        }
#ifdef LUMO_SX7A_488
        supply();
#endif
        mailbox();
        converter();
        outputs();
        cpu.step();
    }

private:
    SX7Link *const link;
    uint8_t *const port;
    uint64_t count = 0;
    uint32_t instructions = 0;  /* the link has room for the low 32 bits */
    uint8_t control = 0, channel = 0, lines = 0;

#ifdef LUMO_SX7A_488
    SX7Infrared ir = {};
    SX7CecBus cec;
    SX7C52Power power;

    /* EDID memories, CEC and infrared, each as often as it needs. */
    void receivers()
    {
        if (!(count & 4095)) {
            sx7a_ddc_sample(&cpu.xram, link, cpu.sfr[SX7C52::P0], cpu.sfr[SX7C52::P1],
                            !(count & 0xfffff));
            cec.sample(&cpu.xram, link, cpu.ticks);
        }
        /* 64 steps take 5 to 20 us, a small part of the shortest CEC pulse. */
        const bool pulls = sx7a_c52_pulls(cpu.sfr[SX7C52::P0], cpu.sfr[0xd2]);
        if (pulls != cec.tv || !(count & 63)) {
            const bool held = cec.held;
            if (cec.run(cpu.ticks, pulls) != held) {
                pin(SX7C52::P0, 0x80, held);
            }
        }
        /* The program itself measures the receiver's pulses, on INT0. */
        if ((!(count & 255) || (ir.edge && !(count & 15))) && sx7_ir_tick(&ir, link, cpu.ticks)) {
            pin(SX7C52::P3, 4, !ir.low);
        }
    }

    void pin(uint8_t at, uint8_t mask, bool high)
    {
        const uint8_t others = cpu.outside[(at >> 4) & 3] & ~mask;
        cpu.drive(at, high ? others | mask : others);
    }

    /* The program switches the main board's supply on port 3.7 and holds its
     * reset while bit 6 of SFR 0xcf is clear. After AC power the main
     * processor is already running and loads this program, which then sets
     * the bit without having cleared it. Count one stop when the supply
     * drops or the reset is asserted, and one start once the reset has
     * stayed released with the supply on. The program pulses the reset for
     * 20 ms during its own power-on sequence. The host stops and restarts
     * the other processors. The controller runs throughout. */
    void supply()
    {
        const unsigned event = power.sample(cpu.sfr[SX7C52::P3] >> 7, cpu.sfr[0xcf] >> 6 & 1);
        if (event) {
            power.record(link, event, cpu.ticks);
        }
    }
#endif

    /* A change of the control lines delivers the main processor's 16 bytes. */
    void mailbox()
    {
        const uint8_t now = __atomic_load_n(&link->control, __ATOMIC_ACQUIRE);
        if (now == control) {
            return;
        }
        uint8_t *packet = cpu.xram.bytes + 0xf810;
        for (unsigned i = 0; i < 16; ++i) {
            packet[i] = __atomic_load_n(&link->tx[i], __ATOMIC_RELAXED);
        }
#ifdef LUMO_SX7A_488
        if (sx7a_watchdog_command(now ^ control, packet)) {
            power.record(link, SX7C52Power::WATCHDOG, cpu.ticks, packet[5]);
        }
#endif
        control = now;
        cpu.sfr[0xb2] = (cpu.sfr[0xb2] & 0xfc) | (now >> 2 & 2) | (now >> 4 & 1);
    }

    /* Ten-bit ADC. SFR 0xf1 selects the channel and starts it, SFRs 0xb1 and
     * 0xb2 hold the result. The M60-D1's program enables the converter once
     * and then only selects a channel before each read, so there every
     * change of the register converts. */
    void converter()
    {
        const uint8_t start = cpu.sfr[0xf1];
        if (start == channel) {
            return;
        }
#ifdef LUMO_SX7A_488
        const bool converts = start & 8;
#else
        const bool converts = start & ~channel & 8;
#endif
        channel = start;
        if (!converts) {
            return;
        }
#ifdef LUMO_SX7A_488
        const uint32_t contacts = __atomic_load_n(&link->keypad, __ATOMIC_ACQUIRE);
        const uint16_t sample = sx7a_keypad_sample(start & 7, contacts);
#else
        const uint16_t sample = (start & 7) == 3 ? 540 : 0;  /* the supply on channel 3 */
#endif
        cpu.sfr[0xb1] = sample >> 2;
        cpu.sfr[0xb2] = (cpu.sfr[0xb2] & 0x3f) | (sample & 3) << 6;
        link->adc_samples++;
    }

    /* Bits 6 and 7 of SFR 0xf4 tell the main processor that the 16 bytes at
     * 0xf800 are a reply or a message. The host also sees them without, and
     * the port latches. */
    void outputs()
    {
#ifdef LUMO_SX7A_488
        const uint32_t latches = cpu.sfr[SX7C52::P0] | cpu.sfr[SX7C52::P1] << 8 |
                                 cpu.sfr[SX7C52::P2] << 16 | uint32_t(cpu.sfr[SX7C52::P3]) << 24;
        if (latches != link->ports) {
            __atomic_store_n(&link->ports, latches, __ATOMIC_RELAXED);
        }
#endif
        const uint8_t now = cpu.sfr[0xf4], rising = now & ~lines;
        lines = now;
        if (!(rising & 0xc0) && count & 1023) {
            return;
        }
        for (unsigned i = 0; i < 16; ++i) {
            __atomic_store_n(&link->rx[i], cpu.xram.bytes[0xf800 + i], __ATOMIC_RELAXED);
        }
        if (rising & 0x40) {
            __atomic_add_fetch(&link->responses, 1, __ATOMIC_RELEASE);
        }
        if (rising & 0x80) {
            __atomic_add_fetch(&link->interrupts, 1, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&link->instructions, instructions, __ATOMIC_RELEASE);
    }
};

#endif
