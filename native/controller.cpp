/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The standby controller as a program (lumo-controller).
 *
 * sim/machine.py starts one copy as soon as the main processor has uploaded
 * the controller's program, and passes that program as a file. The controller
 * itself is hardware/lumo-8052.h. This file connects it to the host.
 *
 * Memory: LUMO_MCU_FD is the file with SX7Link (hardware/lumo-link.h), which
 * the ARM engine and sim/sx7_controller.py share. LUMO_PANEL_FD is the shared
 * display bus of the M60-D1. Only the page with the panel port is mapped.
 *
 * Time: the controller's clock sets the pace for the whole board. This
 * program lets it run in batches of instructions and sleeps until the host's
 * monotonic clock has caught up. On the M60-D1 it publishes how far the other
 * processors may run (hardware/lumo-clock.h), and it stands still while the
 * host pauses the session. LUMO_SX7A_DIVISOR slows everything down.
 *
 * It runs until the sandbox ends. A wrong file, or a program that the core
 * refuses, ends it with status 1, which the app reports. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "lumo-8052.h"
#include "lumo-clock.h"

/* About 0.1 ms on the controller's clock. The clocks of the other
 * processors run on between two batches, up to SX7A_CLOCK_LEAD_NS. */
static const unsigned BATCH = 1024;

[[noreturn]] static void fail(const char *what, const char *why = strerror(errno))
{
    fprintf(stderr, "%s: %s\n", what, why);
    exit(1);
}

/* Map part of a sealed file that the host passed as an open descriptor. */
static uint8_t *shared(const char *variable, off_t size, size_t length, off_t offset)
{
    const char *value = getenv(variable);
    char *end = nullptr;
    const long fd = value ? strtol(value, &end, 10) : -1;
    struct stat st;
    if (fd < 3 || fd > 1048575 || *end || fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        st.st_size != size || fcntl(fd, F_GET_SEALS) != (F_SEAL_GROW | F_SEAL_SHRINK)) {
        fail(variable, "Expected the shared file of this emulator");
    }
    void *memory = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, offset);
    if (memory == MAP_FAILED) {
        fail(variable);
    }
    return static_cast<uint8_t *>(memory);
}

/* The program starts at address 0. What it leaves free reads as 0. */
static void load(const char *name, uint8_t *rom)
{
    const int fd = open(name, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fail(name);
    }
    size_t length = 0;
    ssize_t part;
    while (length < SX7_ROM_BYTES && (part = read(fd, rom + length, SX7_ROM_BYTES - length)) > 0) {
        length += part;
    }
    if (!length) {
        fail(name, "Expected a controller program");
    }
    close(fd);
}

static uint64_t host_ns()
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) {
        fail("clock");
    }
    return uint64_t(now.tv_sec) * 1000000000 + now.tv_nsec;
}

/* Compares the controller's clock with the host's. The deadline is absolute,
 * so late wake-ups do not add up. If the host falls behind,
 * sx7a_pace_deadline() moves all later deadlines. */
class Pacer {
public:
    explicit Pacer(SX7Link *shared) : link(shared), divisor(sx7a_clock_divisor()), origin(host_ns()) {}

    /* Publish the controller's time and wait until the host has reached it. */
    void wait(uint64_t ticks)
    {
        uint64_t now = host_ns();
#ifdef LUMO_SX7A_488
        SX7ClockPace &clock = link->sync;
        const bool paused = __atomic_load_n(&link->hold_clock, __ATOMIC_ACQUIRE);
        if (paused) {
            now = pause(now);
        }
#endif
        const uint64_t due = origin + sx7a_controller_ns(ticks, divisor);
#ifdef LUMO_SX7A_488
        const uint64_t previous = due + __atomic_load_n(&clock.lost, __ATOMIC_RELAXED);
#endif
        const uint64_t deadline = sx7a_pace_deadline(&clock, now, due, divisor);
#ifdef LUMO_SX7A_488
        SX7C52Power::pace(link, now, previous, divisor);
        if (paused) {
            __atomic_store_n(&link->clock_held, 0u, __ATOMIC_RELEASE);
        }
#endif
        if (now < deadline) {
            sleep_until(deadline);
        }
        __atomic_store_n(&link->clock_ticks, ticks, __ATOMIC_RELEASE);
    }

private:
    SX7Link *const link;
    const unsigned divisor;
    uint64_t origin;  /* host time of tick 0, later by every pause */
#ifndef LUMO_SX7A_488
    SX7ClockPace clock = {};  /* nobody else follows it on this board */
#endif

    static void sleep_until(uint64_t deadline)
    {
        const struct timespec until = {time_t(deadline / 1000000000), long(deadline % 1000000000)};
        int result;
        do {
            result = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr);
        } while (result == EINTR);
        if (result) {
            errno = result;
            fail("clock");
        }
    }

#ifdef LUMO_SX7A_488
    /* The host holds the session. Afterwards the controller continues where
     * it stopped: only the origin moves, and no instruction, tick or infrared
     * edge has passed. Returns the host's time at the end. */
    uint64_t pause(uint64_t since)
    {
        __atomic_store_n(&link->clock_held, 1u, __ATOMIC_RELEASE);
        while (__atomic_load_n(&link->hold_clock, __ATOMIC_ACQUIRE)) {
            sleep_until(host_ns() + 10000000);
        }
        const uint64_t now = host_ns();
        origin += now - since;
        return now;
    }
#endif
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "Usage: lumo-controller PROGRAM\n");
        return 2;
    }
    SX7Link *link = reinterpret_cast<SX7Link *>(shared("LUMO_MCU_FD", LINK_BYTES, LINK_BYTES, 0));
#ifdef LUMO_SX7A_488
    uint8_t *panel = shared("LUMO_PANEL_FD", 256 << 20, 4096, 0x500e000) + 0x8b8;
#else
    uint8_t *panel = nullptr;
#endif
    static SX7Controller controller(link, panel);
    load(argv[1], controller.cpu.rom);
    Pacer pacer(link);
    for (;;) {
        pacer.wait(controller.cpu.ticks);
        for (unsigned i = 0; i < BATCH; ++i) {
            controller.step();
        }
    }
}
