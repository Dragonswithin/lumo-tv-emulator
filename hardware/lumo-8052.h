/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Hook for the isolated uCsim C52 model. The ARM and MCU share a pair
 * of 16-byte hardware mailboxes, control lines, and interrupt edges.
 * The hook also stands in for the controller's ADC inputs: the supply on
 * the comparison boards and the two keypad ladders on the 488 board.
 * On that board it counts power cycles of the main board for the lab. It
 * also connects the HDMI-CEC wire of lumo-cec.h to the controller's pin
 * and gives uCsim the interrupt source of that wire. */
#ifndef LUMO_8052_H
#define LUMO_8052_H

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include "lumo-link.h"
#ifdef LUMO_SX7A_488
#include <errno.h>
#include <time.h>
#include <typeinfo>
#include "lumo-c52.h"
#include "lumo-cec.h"
#include "lumo-ddc.h"
#include "lumo-clock.h"
#include "lumo-power.h"
#include "lumo-ir.h"
#endif
#ifdef LUMO_SX7B_DRAW
#include "lumo-lamp.h"
#endif

static SX7Link *open_link(void)
{
    const char *name = getenv("LUMO_MCU_FD");
    if (!name) {
        return nullptr;
    }
    char *end;
    long fd = strtol(name, &end, 10);
    struct stat st;
    if (*end || fd < 3 || fd > 1048575 || fstat(fd, &st) ||
        !S_ISREG(st.st_mode) || st.st_size != LINK_BYTES ||
        fcntl(fd, F_GET_SEALS) != (F_SEAL_GROW | F_SEAL_SHRINK)) {
        exit(1);
    }
    void *mem = mmap(nullptr, LINK_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        exit(1);
    }
    return static_cast<SX7Link *>(mem);
}

#ifdef LUMO_SX7A_488
/* Use simulated cycles, including multi-cycle instructions. An absolute
 * deadline prevents a late host wakeup accumulating across batches. */
static void pace_controller(SX7Link *link, uint64_t ticks)
{
    static const unsigned divisor = sx7a_clock_divisor();
    static uint64_t origin;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) {
        exit(1);
    }
    uint64_t stamp = (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
    if (!origin) {
        origin = stamp;
    }
    /* A deliberately paused setup screen must not accumulate a long
     * catch-up run when the main processors resume. Only this host clock
     * origin moves. No instructions, simulated ticks or IR edges elapse. */
    bool held = __atomic_load_n(&link->hold_clock, __ATOMIC_ACQUIRE);
    if (held) {
        const struct timespec interval = {0, 10000000};
        __atomic_store_n(&link->clock_held, 1u, __ATOMIC_RELEASE);
        while (__atomic_load_n(&link->hold_clock, __ATOMIC_ACQUIRE)) {
            if (nanosleep(&interval, nullptr) && errno != EINTR) {
                exit(1);
            }
        }
        if (clock_gettime(CLOCK_MONOTONIC, &now)) {
            exit(1);
        }
        uint64_t resumed = (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
        origin += resumed - stamp;
        stamp = resumed;
    }
    uint64_t due = origin + sx7a_controller_ns(ticks, divisor);
    uint64_t previous = due + __atomic_load_n(&link->sync.lost, __ATOMIC_RELAXED);
    uint64_t deadline = sx7a_pace_deadline(&link->sync, stamp, due, divisor);
    SX7C52Power::pace(link, stamp, previous, divisor);
    if (held) {
        __atomic_store_n(&link->clock_held, 0u, __ATOMIC_RELEASE);
    }
    if (stamp < deadline) {
        now.tv_sec = deadline / 1000000000;
        now.tv_nsec = deadline % 1000000000;
        int result;
        do {
            result = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &now, nullptr);
        } while (result == EINTR);
        if (result) {
            exit(1);
        }
    }
}

/* This bus is mandatory for the 488 controller. Map only the single page
 * containing the panel port. Keep the shared link ABI and older builds intact. */
static uint8_t *open_panel_port(void)
{
    const char *name = getenv("LUMO_PANEL_FD");
    char *end;
    long fd = name ? strtol(name, &end, 10) : -1;
    struct stat st;
    if (fd < 3 || fd > 1048575 || *end || fstat(fd, &st) ||
        !S_ISREG(st.st_mode) || st.st_size != 256 * 1024 * 1024 ||
        fcntl(fd, F_GET_SEALS) != (F_SEAL_GROW | F_SEAL_SHRINK)) {
        exit(1);
    }
    void *mem = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x500e000);
    if (mem == MAP_FAILED) {
        exit(1);
    }
    return static_cast<uint8_t *>(mem) + 0x8b8;
}

/* uCsim get() on a cl_cell8 reads exactly one byte without invoking
 * register read operators. These unbanked C52 cells are decoded once.
 * Never use this for instruction reads or banked registers. */
static const uint8_t *sx7a_fixed_byte(cl_memory_cell *cell)
{
    if (!cell || typeid(*cell) != typeid(cl_cell8) || !cell->get_data()) {
        exit(1);
    }
    return static_cast<const uint8_t *>(cell->get_data());
}

struct SX7C52Pins {
    const uint8_t *lamp, *p3, *reset, *converter, *output;
    const uint8_t *ie, *tcon, *scon, *t2con;
    const uint8_t *port0, *drivers, *wire_enable, *wire_select;
    cl_port *p0;

    explicit SX7C52Pins(cl_51core *cpu)
        : lamp(sx7a_fixed_byte(cpu->xram->get_cell(0xf01c))),
          p3(sx7a_fixed_byte(cpu->sfr->get_cell(0xb0))),
          reset(sx7a_fixed_byte(cpu->sfr->get_cell(0xcf))),
          converter(sx7a_fixed_byte(cpu->sfr->get_cell(0xf1))),
          output(sx7a_fixed_byte(cpu->sfr->get_cell(0xf4))),
          ie(sx7a_fixed_byte(cpu->sfr->get_cell(IE))),
          tcon(sx7a_fixed_byte(cpu->sfr->get_cell(TCON))),
          scon(sx7a_fixed_byte(cpu->sfr->get_cell(SCON))),
          t2con(sx7a_fixed_byte(cpu->sfr->get_cell(T2CON))),
          port0(sx7a_fixed_byte(cpu->sfr->get_cell(P0))),
          drivers(sx7a_fixed_byte(cpu->sfr->get_cell(0xd2))),
          wire_enable(sx7a_fixed_byte(cpu->sfr->get_cell(0xe8))),
          wire_select(sx7a_fixed_byte(cpu->sfr->get_cell(0xf3))),
          p0(static_cast<cl_port *>(cpu->get_hw(HW_PORT, 0, nullptr))) {}

    bool wire_request() const
    {
        return sx7a_c52_wire_request(*wire_enable, *wire_select,
                                     sx7a_c52_port0(*port0, p0->port_pins, *drivers));
    }
};

static inline const SX7C52Pins &sx7a_pins(cl_51core *cpu)
{
    static const SX7C52Pins pins(cpu);
    return pins;
}

/* The CEC interrupt as uCsim's ninth source, polled last. It has no flag
 * that acceptance could clear. That it shares its priority bit with Timer 1
 * is an assumption. The program raises that bit and uses both for CEC. */
class SX7CecInterrupt : public cl_it_src {
    cl_51core *core;

public:
    explicit SX7CecInterrupt(cl_51core *cpu)
        : cl_it_src(cpu, 9, cpu->sfr->get_cell(0xe8), 0x08, nullptr, 0, 0x4b, false, false,
                    "CEC wire", 9), core(cpu) {}

    bool pending() override { return sx7a_pins(core).wire_request(); }
};
#endif

static void controller_cycle(cl_51core *cpu)
{
    static SX7Link *link = open_link();
    static uint8_t pins, previous, adc;
#ifdef LUMO_SX7A_488
    /* The mailbox exports the low 32 bits. A long interactive session
     * must not clear XRAM when that observational counter wraps. */
    static uint64_t count;
    static uint32_t instructions;
#else
    static uint32_t count;
#endif
    if (!link) {
        return;
    }
    if (!count) {
#ifdef LUMO_SX7B_DRAW
        for (int addr = 0xf010; addr <= 0xf01e; addr++) {
            cpu->xram->set(addr, 0);
        }
#endif
        for (int addr = 0xf800; addr <= 0xf8ff; addr++) {
            cpu->xram->set(addr, 0);
        }
#ifdef LUMO_SX7A_488
        cpu->xram->set(0xfb04, 0);
#endif
    }
    count++;
#ifdef LUMO_SX7A_488
    /* In IDLE one hook call represents a peripheral cycle. Keep the
     * batching counters moving without reporting a CPU instruction. */
    if (cpu->state == stGO) {
        ++instructions;
    }
    static uint8_t *port = open_panel_port();
    const SX7C52Pins &io = sx7a_pins(cpu);
    if (count == 1 || !(count & 1023)) {
        uint64_t ticks = cpu->ticks->get_ticks();
        pace_controller(link, ticks);
        __atomic_store_n(&link->clock_ticks, ticks, __ATOMIC_RELEASE);
    }
    static SX7Infrared ir;
    static SX7CecBus cec;
    if (!(count & 4095)) {
        sx7a_ddc_sample(cpu->xram, link, cpu->sfr->get(0x80), cpu->sfr->get(0x90),
                        !(count & 0xfffff));
        cec.sample(cpu->xram, link, cpu->ticks->get_ticks());
    }
    /* 64 calls take 5 to 20 us, a small part of the shortest CEC pulse. */
    bool pulls = sx7a_c52_pulls(*io.port0, *io.drivers);
    if (pulls != cec.tv || !(count & 63)) {
        bool held = cec.held;
        if (cec.run(cpu->ticks->get_ticks(), pulls) != held) {
            io.p0->set_pin((io.p0->port_pins & ~0x80u) | (held ? 0x80u : 0u));
        }
    }
    if (!(count & 255) || (ir.edge && !(count & 15))) {
        if (sx7_ir_tick(&ir, link, cpu->ticks->get_ticks())) {
            static cl_port *p3 = static_cast<cl_port *>(cpu->get_hw(HW_PORT, 3, nullptr));
            /* Drive just the outside level on P3.2. The simulator latches
             * INT0, and the uploaded controller handles every pulse itself. */
            p3->set_pin((p3->port_pins & ~4u) | (ir.low ? 0 : 4u));
        }
    }
    if (*io.lamp & 7) {
        lamp_cycle(cpu->xram, link, port);
    }
    /* The 488 program switches the main board's supply on port 3.7 and
     * holds its reset while bit 6 of SFR 0xcf is clear. After AC power the
     * main processor is already running and loads this program, which then
     * sets the bit without having cleared it. Count one stop when the
     * supply drops or the reset is asserted, and one start once the reset
     * has stayed released with the supply on. The program pulses the reset
     * for 20 ms during its own power-on sequence. The lab stops and
     * restarts the other processors. The controller runs throughout. */
    static SX7C52Power power;
    int supply = *io.p3 >> 7, released = (*io.reset >> 6) & 1;
    if (unsigned event = power.sample(supply, released)) {
        power.record(link, event, cpu->ticks->get_ticks());
    }
#elif defined(LUMO_SX7B_DRAW)
    lamp_cycle(cpu->xram, link);
#endif
    uint8_t control = __atomic_load_n(&link->control, __ATOMIC_ACQUIRE);
    if (control != pins) {
#ifdef LUMO_SX7A_488
        uint8_t packet[16];
#endif
        for (int i = 0; i < 16; i++) {
            uint8_t byte = __atomic_load_n(&link->tx[i], __ATOMIC_RELAXED);
            cpu->xram->set(0xf810 + i, byte);
#ifdef LUMO_SX7A_488
            packet[i] = byte;
#endif
        }
#ifdef LUMO_SX7A_488
        if (sx7a_watchdog_command(control ^ pins, packet)) {
            power.record(link, SX7C52Power::WATCHDOG, cpu->ticks->get_ticks(), packet[5]);
        }
#endif
        pins = control;
        uint8_t inputs = ((control >> 2) & 2) | ((control >> 4) & 1);
        cpu->sfr->set(0xb2, (cpu->sfr->get(0xb2) & 0xfc) | inputs);
    }
#ifdef LUMO_SX7A_488
    uint8_t start = *io.converter;
    /* The 488 program enables the converter once and then only selects a
     * channel before each read, so convert on every change of the control
     * register. Channels 2 and 3 are its two keypad ladders and idle high. */
    if ((start & 8) && start != adc) {
        uint32_t contacts = __atomic_load_n(&link->keypad, __ATOMIC_ACQUIRE);
        uint16_t sample = sx7a_keypad_sample(start & 7, contacts);
#else
    /* Ten-bit SAR ADC. Channel 3 represents the simulated supply. */
    uint8_t start = cpu->sfr->get(0xf1);
    if ((start & ~adc) & 8) {
        uint16_t sample = (start & 7) == 3 ? 540 : 0;
#endif
        cpu->sfr->set(0xb1, sample >> 2);
        cpu->sfr->set(0xb2, (cpu->sfr->get(0xb2) & 0x3f) | ((sample & 3) << 6));
        link->adc_samples++;
    }
    adc = start;
#ifdef LUMO_SX7A_488
    uint8_t current = *io.output;
#else
    uint8_t current = cpu->sfr->get(0xf4);
#endif
    uint8_t rising = current & ~previous;
    previous = current;
    if ((rising & 0xc0) || !(count & 1023)) {
        for (int i = 0; i < 16; i++) {
            uint8_t value = cpu->xram->get(0xf800 + i);
            __atomic_store_n(&link->rx[i], value, __ATOMIC_RELAXED);
        }
        if (rising & 0x40) {
            __atomic_add_fetch(&link->responses, 1, __ATOMIC_RELEASE);
        }
        if (rising & 0x80) {
            __atomic_add_fetch(&link->interrupts, 1, __ATOMIC_RELEASE);
        }
#ifdef LUMO_SX7A_488
        __atomic_store_n(&link->instructions, instructions, __ATOMIC_RELEASE);
#else
        __atomic_store_n(&link->instructions, count, __ATOMIC_RELEASE);
#endif
    }
}
#endif
