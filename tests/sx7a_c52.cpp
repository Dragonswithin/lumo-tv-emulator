/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Compare the fixed C52 fast paths with the individual sources and timer
 * increments. No controller image or SDK needed. */
#include <cassert>
#include <cstddef>
#include <initializer_list>
#define LUMO_SX7A_488 1
#include "../hardware/lumo-c52.h"
#include "../hardware/lumo-ddc.h"
#include "../hardware/lumo-power.h"

static_assert(offsetof(SX7Link, hdmi) == 65652, "standby HDMI outputs");
static_assert(offsetof(SX7Link, ddc) == 65656 && sizeof(SX7DdcReport) == 64,
              "DDC observations in sim/sx7a_cables.py");
static_assert(offsetof(SX7Link, hold_clock) == 65912 && offsetof(SX7Link, clock_held) == 65916,
              "Controller clock handshake in the shared link");
static_assert(offsetof(SX7Link, power) == 65920 && sizeof(SX7Link::power) == 80,
              "C52 event times in sim/sx7_controller.py");
static_assert(offsetof(SX7Link, intervals) == 66000 && sizeof(SX7Link::intervals) == 72,
              "Other watchdog intervals in sim/sx7_controller.py");
static_assert(offsetof(SX7Link, pacing) == 66072 && sizeof(SX7Link::pacing) == 16,
              "Pacing observations in sim/sx7_controller.py");
static_assert(offsetof(SX7Link, delay) == 66088 && sizeof(SX7Link::delay) == 24,
              "Delay across a restart in sim/sx7_controller.py");
static_assert(sizeof(SX7Link) <= LINK_BYTES, "the link fits its shared file");

static void pacing()
{
    SX7Link link = {};
    const auto &pace = link.pacing;
    const uint64_t due = UINT64_C(123456789123);
    for (unsigned divisor : {1, 2, 4, 6, 8, 16}) {
        SX7C52Power::pace(&link, due - 1, due, divisor);
        assert(pace.layout == 1 && !pace.lag_ms && !pace.peak_ms);
        assert(link.power.sequence && !(link.power.sequence & 1));
        uint32_t seq = link.power.sequence;
        SX7C52Power::pace(&link, due + 999999 * divisor, due, divisor);
        assert(!pace.lag_ms && link.power.sequence == seq);
        /* The same guest lag at every speed. Duration spent paused
         * moves both arguments together and cannot become lateness. */
        uint64_t delay = UINT64_C(21075000000) * divisor;
        link.sync.lost = link.delay.start_ns + delay;
        SX7C52Power::pace(&link, due + delay, due, divisor);
        assert(link.delay.layout && link.delay.running_ms == 21075);
        assert(pace.lag_ms == 21075 && pace.peak_ms == 21075);
        SX7C52Power::pace(&link, due + delay + 3000000 * divisor, due + delay, divisor);
        assert(pace.lag_ms == 3 && pace.peak_ms == 21075);
        assert(pace.stopped_peak_ms == (divisor == 1 ? 0u : 21075u));
        SX7C52Power::record(&link, SX7C52Power::RESET_ASSERTED, 100);
        link.sync.lost += delay;
        SX7C52Power::pace(&link, due + delay * 2, due, divisor);
        assert(pace.stopped_peak_ms == 21075 && pace.peak_ms == 21075);
        assert(link.delay.stopped_ms == 21075 && link.delay.running_ms == 21075);
        SX7C52Power::record(&link, SX7C52Power::START, 200);
        assert(!link.delay.running_ms && link.delay.stopped_ms == 21075);
        assert(link.delay.start_ns == link.sync.lost);
        assert(!pace.lag_ms && !pace.peak_ms && pace.stopped_peak_ms == 21075);
        assert(!link.power.requests && !link.watchdog_requests);
    }
    SX7C52Power::pace(&link, UINT64_MAX, due, 1);
    assert(pace.lag_ms == UINT32_MAX && pace.peak_ms == UINT32_MAX);
}

static void power()
{
    SX7Link link = {};
    SX7C52Power board;
    const auto &trace = link.power;
    /* Initial low levels do not count as a stop. */
    assert(!board.sample(0, 0) && !board.sample(1, 1));
    uint64_t now = UINT64_C(1) << 34;
    board.record(&link, SX7C52Power::WATCHDOG, now);
    assert(trace.sequence == 2 && link.watchdog_requests == 1 && trace.watchdog_at == now);
    for (unsigned signal : {1u, 2u, 3u}) {
        unsigned event = board.sample(!(signal & 1), !(signal & 2));
        assert(event == signal);
        board.record(&link, event, ++now);
        assert(trace.stop_signal == signal && trace.stopped_at == now);
        assert(trace.watchdog_before_stop == (signal == 1 ? now - 1 : 0));
        assert(trace.stops == signal && link.power_offs == signal && link.releases == signal - 1);
        /* A reset pulse during power-up restarts the settle interval,
         * without another stop or premature release. */
        for (unsigned i = 0; i < 199999; ++i) {
            assert(!board.sample(1, 1));
        }
        assert(!board.sample(1, 0));
        for (unsigned i = 0; i < 199999; ++i) {
            assert(!board.sample(1, 1));
        }
        event = board.sample(1, 1);
        assert(event == SX7C52Power::START);
        board.record(&link, event, ++now);
        assert(!board.sample(1, 1));
        assert(trace.starts == signal && link.releases == signal && trace.started_at == now);
        assert(!trace.watchdog_at && trace.sequence == 2 + signal * 4);
        assert(link.watchdog_requests == 1);
    }
    const auto &other = link.intervals;
    board.record(&link, SX7C52Power::WATCHDOG, ++now, 40);
    board.record(&link, SX7C52Power::WATCHDOG, ++now, 60);
    assert(other.layout == 1 && other.running.count == 2 && !other.stopped.count);
    assert(other.running.first_seconds == 40 && other.running.first_at == now - 1);
    assert(other.running.last_seconds == 60 && other.running.last_at == now);
    assert(link.watchdog_requests == 1 && !trace.requests);
    board.record(&link, SX7C52Power::WATCHDOG, ++now);
    board.record(&link, SX7C52Power::WATCHDOG, ++now);
    assert(trace.request_layout == 1 && trace.requests == 2 && trace.first_request_at == now - 1);
    board.record(&link, SX7C52Power::RESET_ASSERTED, ++now);
    assert(other.stopped.count == 2 && other.stopped.last_at == now - 3);
    /* A late delivery increments the lifetime counter only. */
    board.record(&link, SX7C52Power::WATCHDOG, ++now);
    assert(link.watchdog_requests == 4 && trace.watchdog_before_stop == now - 2);
    assert(trace.requests_before_stop == 2 && trace.first_before_stop == now - 3);
    board.record(&link, SX7C52Power::START, ++now);
    assert(!trace.requests && !trace.first_request_at && !trace.watchdog_at);
    assert(!other.running.count && !other.running.first_at && !other.running.last_at);
    assert(other.stopped.count == 2 && other.stopped.last_seconds == 60);
    board.record(&link, SX7C52Power::WATCHDOG, ++now);
    assert(trace.requests == 1 && trace.first_request_at == now && link.watchdog_requests == 5);
    assert(trace.requests_before_stop == 2 && trace.first_before_stop == now - 5);
}

static void ddc()
{
    struct Ram {
        uint8_t bytes[0x10000];
        uint8_t get(unsigned addr) const { assert(addr < sizeof(bytes)); return bytes[addr]; }
    } ram = {};
    SX7Link link = {};
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t *e = ram.bytes + 0xfc00 + 256 * i;
        memset(e + 1, 255, 6);
        e[126] = 1;
        e[127] = 5;
        e[128] = 2;
        e[129] = 3;
        e[130] = 6;
        e[132] = 0x41;
        e[133] = 16 + i;
        e[255] = 256 - (2 + 3 + 6 + 65 + 16 + i);
    }
    for (unsigned mask = 0; mask <= 15; ++mask) {
        ram.bytes[0xfb04] = 0xf0 | mask;
        for (unsigned pins = 0; pins <= 15; ++pins) {
            sx7a_ddc_sample(&ram, &link, pins >> 1, pins << 3, false);
            assert(link.hdmi == (pins | (mask << 4) | (mask << 8)));
            for (unsigned i = 0; i < 4; ++i) {
                const SX7DdcReport &p = link.ddc[i];
                assert(p.begin == p.end);
                assert(p.caps.vic[0] == ((mask >> i & 1) ? (1u << (16 + i)) : 0));
            }
        }
    }
    uint32_t previous = link.ddc[2].begin;
    sx7a_ddc_sample(&ram, &link, 7, 8, true);
    assert(link.ddc[2].begin == previous);
    ram.bytes[0xfeff] ^= 1;
    sx7a_ddc_sample(&ram, &link, 7, 8, true);
    assert(link.ddc[2].begin != previous);
    assert(link.ddc[2].caps.flags == (SX7A_EDID_WRITTEN | SX7A_EDID_CTA_CHECKSUM));
    assert(link.hdmi == 0xbff);
    /* Retry a late correction at the next pin sample, even if DDC and
     * HPD stay high. Repeated failures must not publish new reports. */
    uint32_t pending = link.ddc[2].begin, neighbor = link.ddc[0].begin;
    assert(!link.ddc[2].caps.vic[0]);
    sx7a_ddc_sample(&ram, &link, 7, 8, false);
    assert(link.hdmi == 0xbff && link.ddc[2].begin == pending);
    ram.bytes[0xfeff] ^= 1;
    sx7a_ddc_sample(&ram, &link, 7, 8, false);
    assert(link.hdmi == 0xfff && link.ddc[2].begin != pending);
    assert(link.ddc[2].begin == link.ddc[2].end && link.ddc[2].caps.vic[0] == (1u << 18));
    assert(link.ddc[0].begin == neighbor);
    ram.bytes[0xfb04] = 0;
    sx7a_ddc_sample(&ram, &link, 0, 0, false);
    assert(!link.hdmi && !link.ddc[2].caps.flags);
}

struct Cell {
    uint8_t value;
    unsigned get() const { return value; }
    unsigned set(unsigned data) { return value = data; }
};

struct Register {
    uint8_t value = 0;
    unsigned width = 8, mask = 255, calls = 0;
    bool read_only = false;
    virtual ~Register() = default;
    unsigned get_width() const { return width; }
    unsigned get_mask() const { return mask; }
    bool get_flag(int flag) const { assert(flag == 16); return read_only; }
    void *get_data() { return &value; }
    unsigned get() { ++calls; return value; }
    unsigned set(unsigned v)
    {
        ++calls;
        if (!read_only) {
            value = v & mask;
        }
        return value;
    }
};

static void registers()
{
    struct Plain : Register {} a, b;
    struct Custom : Plain {} other;
    SX7C52TimerByte<Register, Plain> lo, hi;
    lo.bind(&a, 16);
    hi.bind(&b, 16);
    assert(lo.data == &a.value && hi.data == &b.value);
    a.value = 254;
    b.value = 255;
    int carries = 0;
    sx7a_c52_baud(&lo, &hi, 6, [&]() {
        assert(!a.value && !b.value);
        ++carries;
        lo.set(254);
        hi.set(255);
    });
    assert(carries == 3 && lo.get() == 254 && hi.get() == 255);
    assert(lo.set(256) == 0 && !a.value && !a.calls && !b.calls);
    lo.bind(&other, 16);
    assert(!lo.data && lo.set(131) == 131 && other.calls == 1);
    a.read_only = true;
    lo.bind(&a, 16);
    assert(!lo.data && !lo.set(255) && !lo.get() && a.calls == 2);
    a.read_only = false;
    a.width = 1;
    lo.bind(&a, 16);
    assert(!lo.data);
    a.width = 8;
    a.mask = 0x0f;
    lo.bind(&a, 16);
    assert(!lo.data && lo.set(255) == 15 && a.calls == 3);
}

static void interrupts()
{
    for (unsigned ie = 0; ie < 256; ++ie) {
        for (unsigned tc = 0; tc < 256; ++tc) {
            for (unsigned pair = 0; pair < 16; ++pair) {
                unsigned serial = (pair & 3) | 0xfc;
                unsigned timer2 = (pair << 4) | 0x3f;
                bool expected = ((ie & 1) && (tc & 2)) || ((ie & 2) && (tc & 32)) ||
                                ((ie & 4) && (tc & 8)) || ((ie & 8) && (tc & 128)) ||
                                ((ie & 16) && (serial & 1)) || ((ie & 16) && (serial & 2)) ||
                                ((ie & 32) && (timer2 & 64)) || ((ie & 32) && (timer2 & 128));
                assert(sx7a_c52_pending(ie, tc, serial, timer2) == expected);
            }
        }
    }
}

/* A poll nobody answers: pull the CEC wire low, release it, read it. */
static void cec()
{
    assert(!(sx7a_c52_port0(0x7f, 0xff, 0x80) & 0x80));
    assert(sx7a_c52_port0(0x7f, 0xff, 0x00) & 0x80);
    /* Another device holding the wire low acknowledges the poll. */
    assert(!(sx7a_c52_port0(0x7f, 0x7f, 0x00) & 0x80));
    assert(!(sx7a_c52_port0(0xff, 0x7f, 0x80) & 0x80));
    /* The rest of the port ignores the enables. */
    for (unsigned latch = 0; latch < 256; latch += 5) {
        for (unsigned pins = 0; pins < 256; pins += 3) {
            for (unsigned enable : {0x00u, 0x55u, 0x7fu, 0xffu}) {
                assert((sx7a_c52_port0(latch, pins, enable) & 0x7f) == (latch & pins & 0x7f));
            }
        }
    }
    /* The program itself pulls only with a low latch and its driver on. */
    assert(sx7a_c52_pulls(0x7f, 0x80) && !sx7a_c52_pulls(0x7f, 0x7f));
    assert(!sx7a_c52_pulls(0xff, 0xff) && !sx7a_c52_pulls(0xff, 0x00));
    /* The wire's interrupt has one enable bit and one bit for the level. */
    for (unsigned enable = 0; enable < 256; ++enable) {
        for (unsigned select : {0x00u, 0x7fu, 0x80u, 0xffu}) {
            for (unsigned port : {0x00u, 0x7fu, 0x80u, 0xffu}) {
                bool low = !(port & 0x80), wants_low = select & 0x80;
                assert(sx7a_c52_wire_request(enable, select, port) ==
                       ((enable & 8) && low == wants_low));
            }
        }
    }
}

static void baud(unsigned initial, unsigned reload, int ticks)
{
    Cell lo = {uint8_t(initial)}, hi = {uint8_t(initial >> 8)};
    int events = 0, wanted = 0;
    sx7a_c52_baud(&lo, &hi, ticks, [&]() {
        assert(!lo.get() && !hi.get());
        ++events;
        lo.set(reload);
        hi.set(reload >> 8);
    });
    for (int i = 0; i < ticks; i++) {
        if (++initial > 0xffff) {
            initial = reload;
            ++wanted;
        }
    }
    assert(hi.get() * 256 + lo.get() == initial && events == wanted);
}

int main()
{
    cec();
    pacing();
    power();
    ddc();
    registers();
    interrupts();
    for (unsigned i = 0; i <= 0xffff; i++) {
        for (unsigned reload : {0, 1, 0xfff9, 0xffff}) {
            for (int ticks : {0, 1, 6, 24}) {
                baud(i, reload, ticks);
            }
        }
    }
    baud(0xf810, 0x12ff, 160000);
    baud(0xfffc, 0xffff, 900);
}
