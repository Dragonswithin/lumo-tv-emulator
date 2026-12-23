/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the SX7A display processor's frame source, independently of ARM IRQ 116. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
static uint32_t sx7_get(uint8_t *regs, uint32_t address, unsigned size);
static void sx7_put(uint8_t *regs, uint32_t address, unsigned size, uint32_t word);

#include "../hardware/lumo-source.h"
#include "../hardware/lumo-clock.h"
#include "../hardware/lumo-feed.h"

#define PANEL_STATUS  0x19a00358u
#define PANEL_CONTROL 0x19a00134u
#define PANEL_ENABLE 0x19a00130u
#define PANEL_TIMING 0x19a00808u
#define DETN_LINE (1ULL << 30)
#define PANEL_LINE (1ULL << 35)

typedef struct {
    uint8_t *registers, *video;
    SX7Scan panel, processor;
    SX7Capture capture;
    SX7Feed feed;
} SX7Media;

static uint8_t cells[0x910000];
static uint8_t video[0x6280];
static uint32_t active;
static uint8_t pll[2];
static uint8_t scanout[MPD_STRIDE]; /* the decoder's channel 0 */

static uint32_t sx7_panel_flags(uint8_t *regs)
{
    assert(regs == cells);
    return active;
}

static uint32_t sx7_get(uint8_t *regs, uint32_t address, unsigned size)
{
    uint32_t word = 0;
    if (regs == video) {
        assert(size == 4 && address <= sizeof(video) - size);
        memcpy(&word, video + address, size);
        return word;
    }
    if (address == 0x1500e87b || address == 0x1500e892) {
        assert(size == 1);
        return pll[address == 0x1500e892];
    }
    if (address - MPD_PORT < sizeof(scanout)) {
        assert(size == 4);
        memcpy(&word, scanout + (address - MPD_PORT), size);
        return word;
    }
    assert(address >= 0x19300000 && address <= 0x19c0fffc && (size == 1 || size == 4));
    memcpy(&word, regs + (address - 0x19300000), size);
    return word;
}

static void sx7_put(uint8_t *regs, uint32_t address, unsigned size, uint32_t word)
{
    if (regs == video) {
        assert(size == 4 && address <= sizeof(video) - size);
        memcpy(video + address, &word, size);
        return;
    }
    assert(address >= 0x19300000 && address <= 0x19c0fffc && (size == 1 || size == 4));
    memcpy(regs + (address - 0x19300000), &word, size);
}

#include "../hardware/lumo-panel.h"

static void control(SX7Media *s, uint32_t reg, uint32_t value)
{
    sx7_put(s->registers, reg, 4, value);
    assert(panel_write(s, reg, value));
}

static unsigned counter(unsigned reg)
{
    return (sx7_get(cells, reg, 1) << 8) | sx7_get(cells, reg + 1, 1);
}

static void check_timings(void)
{
    const unsigned counts[] = {171, 153, 153, 153, 114, 0};
    for (unsigned p = 0; p < 6; ++p) {
        unsigned count = 0;
        for (unsigned word = 0; word < 65536; ++word) {
            if (!sx7a_source_valid(p, word)) {
                continue;
            }
            ++count;
            SX7Capture c = {0};
            const SX7Timing *m = SX7A_MODE(word);
            unsigned hz = sx7a_pixel_hz(word);
            unsigned pixels = sx7a_period(m);
            assert(hz >= 23 * pixels && hz <= 120 * pixels);
            assert(sx7a_tmds_hz(word) <= (p ? 375000000 : 600000000));
            /* Poll at uneven intervals. Compare every published edge
             * with the ideal raster, including missed and repeated polls. */
            assert(!sx7a_sample(&c.rx, p, word, 0));
            int64_t start = c.rx.acquire;
            /* A late observation of PLL lock must not move the source
             * clock. Include delays longer than one input period. */
            SX7Receiver late = c.rx;
            int64_t delay = 70000000 + word;
            uint64_t periods = ((delay + 1) * hz - 1) / (1000000000ULL * pixels);
            assert(sx7a_sample(&late, p, word, start + delay) == word);
            assert(sx7a_edge(&late, start + delay));
            assert(late.first == start && late.edges == periods + 1 && late.sampled_edges == 1);
            assert(late.last == start + (int64_t)(periods * pixels * 1000000000 / hz));
            assert(late.next == start + (int64_t)((periods + 1) * pixels * 1000000000 / hz));
            assert(!sx7a_edge(&late, late.next - 1));
            assert(sx7a_edge(&late, late.next));
            assert(late.edges == periods + 2 && late.sampled_edges == 2);
            assert(start && sx7a_sample(&c.rx, p, word, start) == word);
            for (int64_t ns = 0; ns < 4100000000; ns += 11000457 + ns % 7921031) {
                uint64_t expected = ((ns + 1) * hz - 1) / (UINT64_C(1000000000) * pixels);
                uint64_t old = c.rx.edges;
                assert(sx7a_edge(&c.rx, start + ns) == (old <= expected));
                assert(c.rx.edges == expected + 1 && c.rx.sampled_edges <= c.rx.edges);
                assert((uint64_t)(c.rx.last - start) == expected * pixels * 1000000000 / hz);
                assert(c.rx.last <= start + ns && c.rx.next > start + ns);
            }
            sx7a_avi(&c, word);
            unsigned check = 0;
            for (unsigned i = 0; i < sizeof(c.avi); ++i) {
                check += c.avi[i];
            }
            assert((check & 255) == 0);
            assert(c.avi[0] == 0x82 && c.avi[1] == 2 && c.avi[2] == 13);
            assert((c.avi[4] >> 5) == SX7A_COLOR(word));
            assert(c.avi[7] == ((word & 128) ? 0 : (word & 127)));
            assert(c.avi[8] == (m->width == 1440));
        }
        assert(count == counts[p]);
    }
    assert(!sx7a_source_valid(0, 0x18010));
    assert(!sx7a_source_valid(4, 0x8061));
    assert(sx7a_tmds_hz(0x8661) == 297000000);
    assert(sx7a_tmds_hz(0x8061) == 594000000);
    assert(sx7a_tmds_hz(0x8110) == 148351648);
    /* Repeated polling or skipping over seconds of input must lead to
     * the same edge times. A fractional source cannot silently run at 60. */
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t word = (uint32_t[]){0x803f, 0x8110, 0x8005}[i];
        SX7Receiver a = {.stable = word}, b = a;
        int64_t target = i == 1 ? 1001000000 : 1000000000;
        unsigned edges = i ? 60 : 120;
        for (unsigned n = 0; n < edges; ++n) {
            assert(sx7a_edge(&a, a.next));
            assert(!sx7a_edge(&a, a.last));
        }
        assert(a.next >= target && a.next - target <= 3);
        assert(sx7a_edge(&b, a.next - 1));
        assert(b.next == a.next && b.fraction == a.fraction);
        assert(a.edges == edges && b.edges == edges && a.last == b.last);
        assert(a.sampled_edges == edges && b.sampled_edges == 1);
        assert(sx7a_edge(&b, INT64_C(86400000000000)));
        assert(b.last <= INT64_C(86400000000000) && b.next > INT64_C(86400000000000));
        assert(sx7a_edge(&b, INT64_MAX));
        assert(b.next == INT64_MAX);
    }
}

static void rx_write(SX7Media *m, unsigned reg, uint8_t data)
{
    sx7_put(m->registers, reg, 1, sx7a_receiver_write(m, reg, data));
}

/* Replay the stock receiver's packet selector, header and payload loop,
 * then N, CTS and the frequency byte. No stock image or output device. */
static void check_hdmi_audio(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = {.registers = cells, .video = video};
    static const unsigned channels[] = {2, 0, 1, 3};
    static const unsigned rates[] = {32000, 44100, 48000};
    static const unsigned codes[] = {3, 0, 2};
    static const unsigned n[] = {4096, 6272, 6144}, cts[] = {148500, 165000, 148500};
    for (unsigned port = 0; port < 4; ++port) {
        int64_t t = port * INT64_C(5000000000);
        unsigned ch = channels[port];
        sx7_put(cells, SX7A_RX_SELECT, 1, ch);
        sx7_put(video, SX7A_CABLES, 4, 1u << port);
        sx7_put(video, SX7A_SOURCE(port), 4, 0x8010);
        sx7_put(video, SX7A_DDC_LINES, 4, 0x111u << ch);
        sx7_put(video, SX7A_AUDIO_MODE(port), 4, 9);
        sx7_put(video, SX7A_RX_STEREO(ch), 4, 0x49); /* 16 bits only. */
        receiver_tick(&m, t);
        receiver_tick(&m, t + SX7A_PLUG_NS);
        t = m.capture.rx.acquire;
        assert(t);
        receiver_tick(&m, t);
        unsigned key = (port + 1) * 65536 + 0x8010;
        assert(m.capture.measured == key && !m.capture.audio.mode);
        assert(!(sx7_get(cells, SX7A_RX_INFO, 1) & SX7A_RX_AUDIO));
        sx7_put(video, SX7A_RX_STEREO(ch), 4, 0x1ff);
        for (unsigned mode = 1; mode <= 9; ++mode) {
            unsigned r = (mode - 1) / 3;
            sx7_put(video, SX7A_AUDIO_MODE(port), 4, mode);
            t = m.capture.rx.next;
            receiver_tick(&m, t - 1);
            assert(!sx7_get(video, SX7A_AUDIO_REPORT + 4, 4));
            receiver_tick(&m, t);
            assert(sx7_get(video, SX7A_AUDIO_REPORT + 4, 4) == key);
            assert(sx7_get(video, SX7A_AUDIO_REPORT + 8, 4) == mode);
            assert((sx7_get(cells, SX7A_RX_INFO, 1) & 10) == 10);
            rx_write(&m, SX7A_RX_INFO, SX7A_RX_AUDIO);
            assert(sx7_get(cells, SX7A_RX_INFO, 1) == SX7A_RX_AVI);
            rx_write(&m, SX7A_RX_PACKET, 0x84);
            assert(sx7a_packet_read(&m, SX7A_RX_DATA, 0) == 0x84);
            rx_write(&m, SX7A_RX_PACKET, 0x82);
            assert(sx7a_packet_read(&m, SX7A_RX_DATA, 0) == 0x82);
            rx_write(&m, SX7A_RX_PACKET, 0x84);
            for (unsigned i = 1; i < 14; ++i) {
                sx7a_packet_read(&m, SX7A_RX_DATA + i, 0);
            }
            assert(!m.capture.audio.sampled);
            uint8_t pkt[14], sum = 0;
            for (unsigned i = 0; i < sizeof(pkt); ++i) {
                pkt[i] = sx7a_packet_read(&m, SX7A_RX_DATA + i, 0);
                sum += pkt[i];
            }
            assert(!sum && pkt[0] == 0x84 && pkt[1] == 1 && pkt[2] == 10);
            assert(pkt[4] == 0x11 && (pkt[5] >> 2) == r + 1 && (pkt[5] & 3) == 1 + (mode - 1) % 3);
            assert(!memcmp(video + SX7A_AUDIO_REPORT + 32, pkt, sizeof(pkt)));
            assert(m.capture.audio.sampled == SX7A_AUDIO_PACKET_READ);
            for (unsigned i = 0; i < 6; ++i) {
                unsigned expected = (i < 3 ? n[r] : cts[r]) >> (8 * (i % 3));
                assert(sx7a_packet_read(&m, SX7A_RX_N + i, 0) == (uint8_t)expected);
            }
            assert(sx7a_packet_read(&m, SX7A_RX_FREQ, 0) == codes[r]);
            assert(sx7a_packet_read(&m, SX7A_RX_FREQ, 0xb0) == (0xb0 | codes[r]));
            assert(sx7a_packet_read(&m, SX7A_RX_CTS + 2, 0xfc) == (0xf0 | (cts[r] >> 16)));
            assert((sx7_get(video, SX7A_AUDIO_REPORT + 20, 4) & 7) == 7);
            assert(sx7a_packet_read(&m, SX7A_RX_FS, 0xff) == (0x8f | (r + 1) << 4));
            assert((sx7_get(video, SX7A_AUDIO_REPORT + 20, 4) & 15) == 15);
            unsigned tag = sx7_get(video, SX7A_AUDIO_REPORT, 4);
            assert(tag && tag == sx7_get(video, SX7A_AUDIO_REPORT + 48, 4));
        }
        t += 1000000000;
        receiver_tick(&m, t);
        assert(m.capture.audio.frames == 48000 && (sx7_get(cells, SX7A_RX_INFO, 1) & SX7A_RX_AUDIO));
        sx7_put(video, SX7A_AUDIO_MODE(port), 4, UINT32_MAX);
        receiver_tick(&m, t + 1);
        assert(!m.capture.audio.mode && !sx7_get(video, SX7A_AUDIO_REPORT + 4, 4));
        assert(!sx7a_packet_read(&m, SX7A_RX_N, 0));
        assert(sx7a_packet_read(&m, SX7A_RX_FS, 0xff) == 0x8f);
        assert(!sx7a_packet_read(&m, SX7A_RX_DATA, 0xff));
        assert(!(sx7_get(cells, SX7A_RX_INFO, 1) & SX7A_RX_AUDIO));
        assert(m.capture.measured == key); /* Sound did not tear down video. */
        sx7_put(video, SX7A_AUDIO_MODE(port), 4, 7);
        t = m.capture.rx.next;
        receiver_tick(&m, t);
        assert(m.capture.audio.mode == 7 && !m.capture.audio.sampled);
        sx7_put(video, SX7A_CABLES, 4, 0);
        receiver_tick(&m, t + 1);
        assert(!m.capture.audio.mode && !sx7_get(video, SX7A_AUDIO_REPORT + 4, 4));
        assert(!sx7_get(video, SX7A_AUDIO_REPORT + 32, 4));
    }
    /* Fractional and UHD rates, with the actual 4:2:0 TMDS divisor. */
    for (unsigned code = 1; code < 256; ++code) {
        for (unsigned color = 0; color < 4; ++color) {
            for (unsigned family = 0; family <= 1; ++family) {
                unsigned word = 0x8000 | code | (color << 9) | (family << 8);
                if (!sx7a_source_valid(0, word)) {
                    continue;
                }
                uint32_t hz = sx7a_tmds_hz(word);
                for (unsigned i = 0; i < 3; ++i) {
                    SX7Audio a = {0};
                    sx7a_audio_begin(&a, 3 * i + 1, hz);
                    assert(a.n && a.n < (1u << 20) && a.cts && a.cts < (1u << 20));
                    uint64_t expected = (uint64_t)128 * rates[i] * a.cts;
                    uint64_t actual = (uint64_t)hz * a.n;
                    uint64_t diff = expected < actual ? actual - expected : expected - actual;
                    assert(diff * 1000000 <= 25 * expected);
                }
            }
        }
    }
}

static void check_capture(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = {.registers = cells, .video = video};
    const unsigned channels[] = {2, 0, 1, 3};
    const uint64_t line = 1ULL << SX7A_CAP_IRQ;
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0x18380);
    sx7_put(cells, SX7A_CAP_STATUS, 4, 0x40123456);
    sx7_put(cells, SX7A_RX_PACKET, 1, 0x82);
    sx7_put(cells, SX7A_RX_STATUS, 1, 0x8f);
    assert(sx7a_receiver_write(&m, SX7A_RX_EVENTS, 0xff) == 0);
    assert(sx7a_receiver_write(&m, SX7A_RX_LINK, 0x20) == 0);
    assert(sx7a_receiver_write(&m, SX7A_RX_INFO, 0xff) == 0);
    assert(sx7a_receiver_write(&m, SX7A_RX_INFO + 1, 0xff) == 0xff);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned chan = channels[i];
        int64_t t = i * INT64_C(1000000000);
        sx7_put(cells, SX7A_RX_SELECT, 1, chan);
        sx7_put(video, SX7A_CABLES, 4, 1u << i);
        sx7_put(video, SX7A_SOURCE(i), 4, 0x8010);
        receiver_tick(&m, t);
        assert(sx7_get(cells, SX7A_RX_STATUS, 1) == 0x9f);
        assert(!sx7_get(video, SX7A_RX_CLOCK, 4));
        sx7a_monitor_hpd(&m, 0x90 | chan);
        receiver_tick(&m, t);
        /* A pending high request, or either a disabled or invalid
         * descriptor, must leave the test source off. */
        for (unsigned missing = 1; missing <= 0x100; missing <<= 4) {
            sx7_put(video, SX7A_DDC_LINES, 4, (0x111u ^ missing) << chan);
            receiver_tick(&m, t);
            assert(!m.capture.rx.requested);
        }
        sx7_put(video, SX7A_DDC_LINES, 4, 0x111u << chan);
        receiver_tick(&m, t);
        assert(!m.capture.rx.requested && m.capture.drive_at[chan] == t + 500000000);
        receiver_tick(&m, t + 499999999);
        assert(!m.capture.rx.requested && !sx7_get(video, SX7A_RX_CLOCK, 4));
        t += 500000000;
        receiver_tick(&m, t);
        assert(m.capture.rx.requested == 0x8010);
        receiver_tick(&m, t + 33333333);
        assert(!sx7_get(video, SX7A_RX_CLOCK, 4) && !panel_pending(&m));
        receiver_tick(&m, t + 33333334);
        unsigned expected = (i + 1) * 65536 + 0x8010;
        assert(sx7_get(video, SX7A_RX_CLOCK, 4) == expected);
        assert(sx7_get(video, SX7A_RX_EDGES + 4, 4) == expected);
        assert(sx7_get(video, SX7A_RX_EDGES + 8, 4) == 1);
        assert(sx7_get(video, SX7A_RX_EDGES + 16, 4) == 0);
        assert(sx7_get(video, SX7A_RX_EDGES + 28, 4) == 1);
        assert(sx7_get(video, SX7A_RX_EDGES, 4) == sx7_get(video, SX7A_RX_EDGES + 36, 4));
        assert(sx7_get(cells, SX7A_RX_STATUS, 1) == 0xff);
        assert(sx7a_receiver_write(&m, SX7A_RX_LINK, 0x20) == 0x08);
        sx7_put(cells, SX7A_RX_LINK, 1, sx7a_receiver_write(&m, SX7A_RX_LINK, 8));
        receiver_tick(&m, t + 33333335);
        assert(!sx7_get(cells, SX7A_RX_LINK, 1));
        assert(sx7_get(cells, SX7A_RX_COUNT, 4) == 44132);
        assert(counter(SX7A_RX_SIZE) == 2200 && counter(SX7A_RX_SIZE + 2) == 1125);
        assert(counter(SX7A_RX_SIZE + 4) == 1920 && counter(SX7A_RX_SIZE + 6) == 1080);
        sx7a_measurement_read(&m, SX7A_RX_COUNT, 4);
        sx7a_measurement_read(&m, SX7A_RX_SIZE, 4);
        for (unsigned j = 4; j < 8; ++j) {
            assert(!sx7_get(video, SX7A_RX_READ, 4));
            sx7a_measurement_read(&m, SX7A_RX_SIZE + j, 1);
        }
        assert(sx7_get(video, SX7A_RX_READ, 4) == expected);
        assert(sx7a_packet_read(&m, SX7A_RX_DATA + 7, 0) == 16);
        assert(sx7a_packet_read(&m, SX7A_RX_DATA + 17, 0x56) == 0x56);
        assert(!sx7_get(video, SX7A_AVI_READ, 4));
        assert(sx7a_packet_read(&m, SX7A_RX_DATA, 0) == 0x82);
        rx_write(&m, SX7A_RX_PACKET, 3);
        assert(sx7a_packet_read(&m, SX7A_RX_DATA, 0x33) == 0x33);
        rx_write(&m, SX7A_RX_PACKET, 0x82);
        for (unsigned j = 1; j < 17; ++j) {
            sx7a_packet_read(&m, SX7A_RX_DATA + j, 0);
        }
        assert(!sx7_get(video, SX7A_AVI_READ, 4));
        for (unsigned j = 0; j < 17; ++j) {
            assert(!sx7_get(video, SX7A_AVI_READ, 4));
            assert(sx7a_packet_read(&m, SX7A_RX_DATA + j, 0) == m.capture.avi[j]);
        }
        assert(sx7_get(video, SX7A_AVI_READ, 4) == expected);
        assert(!memcmp(video + SX7A_AVI_READ + 4, m.capture.avi, 17));
        assert(panel_pending(&m) == line);
        assert(sx7_get(cells, SX7A_CAP_STATUS, 4) == 0xc3123456);
        control(&m, SX7A_CAP_CLEAR, 0x030000);
        assert(panel_pending(&m) == line);
        assert(!m.capture.rx.cleared);
        control(&m, SX7A_CAP_CLEAR, 0x800000);
        assert(m.capture.rx.cleared == 1);
        control(&m, SX7A_CAP_CLEAR, 0x800000);
        assert(m.capture.rx.cleared == 1);
        assert(panel_pending(&m) == 0);
        assert(sx7_get(cells, SX7A_CAP_STATUS, 4) == 0x40123456);
        assert(sx7a_receiver_write(&m, SX7A_RX_INFO, 1) == 2);
        sx7_put(cells, SX7A_RX_INFO, 1, sx7a_receiver_write(&m, SX7A_RX_INFO, 2));
        assert(sx7_get(cells, SX7A_RX_INFO, 1) == 0);
        sx7_put(video, SX7A_SOURCE(i), 4, 0x8661);
        receiver_tick(&m, t + 40000000);
        assert(!sx7_get(video, SX7A_RX_CLOCK, 4) && !sx7_get(video, SX7A_RX_READ, 4));
        assert(!sx7_get(video, SX7A_RX_EDGES + 4, 4));
        assert(!m.capture.rx.cleared);
        assert(!sx7a_packet_read(&m, SX7A_RX_DATA, 1));
        assert(!sx7_get(video, SX7A_AVI_READ, 4));
        receiver_tick(&m, t + 80000000);
        assert(counter(SX7A_RX_SIZE) == 2200 && counter(SX7A_RX_SIZE + 2) == 2250);
        assert(counter(SX7A_RX_SIZE + 4) == 1920 && counter(SX7A_RX_SIZE + 6) == 2160);
        assert(sx7a_packet_read(&m, SX7A_RX_DATA + 4, 0) == 0x70);
        assert(sx7a_packet_read(&m, SX7A_RX_DATA + 7, 0) == 97);
        assert(sx7_get(cells, SX7A_RX_INFO, 1) == 2);
        control(&m, SX7A_CAP_CLEAR, 0x830000);
        sx7a_monitor_hpd(&m, 0xa0 | chan);
        receiver_tick(&m, t + 81000000);
        assert(sx7_get(video, SX7A_RX_CLOCK, 4));
        sx7_put(video, SX7A_DDC_LINES, 4, 0x110u << chan);
        receiver_tick(&m, t + 82000000);
        assert(!m.capture.drive_at[chan]);
        assert(!sx7_get(video, SX7A_RX_CLOCK, 4) && !sx7_get(cells, SX7A_RX_COUNT, 4));
        assert(!sx7_get(cells, SX7A_RX_LINK, 1));
        assert(sx7_get(cells, SX7A_RX_STATUS, 1) == 0x9f);
        sx7_put(video, SX7A_CABLES, 4, 0);
        receiver_tick(&m, t + 500000000);
        assert(sx7_get(cells, SX7A_RX_STATUS, 1) == 0x8f && !panel_pending(&m));
    }
}

static void check_redetection(void)
{
    SX7Media m = {.registers = cells, .video = video};
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    sx7_put(cells, SX7A_RX_SELECT, 1, 2);
    sx7_put(video, SX7A_DDC_LINES, 4, 0x444);
    sx7_put(video, SX7A_CABLES, 4, 1);
    rx_write(&m, SX7A_RX_MODE, 0xf0);
    rx_write(&m, SX7A_RX_MODE, 0xb0);
    receiver_tick(&m, 0);
    receiver_tick(&m, SX7A_PLUG_NS);
    assert(!m.capture.detect_pending && !sx7_get(cells, SX7A_RX_LINK, 1));

    /* A 594 MHz clock arrives before the display CPU's HPD request.
     * It consumes the first event, then restarts the detector. */
    sx7_put(video, SX7A_SOURCE(0), 4, 0x8061);
    receiver_tick(&m, SX7A_PLUG_NS);
    receiver_tick(&m, m.capture.rx.acquire);
    assert(sx7_get(cells, SX7A_RX_LINK, 1) == 8);
    rx_write(&m, SX7A_RX_LINK, 8);
    rx_write(&m, SX7A_RX_MODE, 0x30);
    sx7a_monitor_hpd(&m, 0x92);
    receiver_tick(&m, m.capture.rx.next);
    assert(!sx7_get(cells, SX7A_RX_LINK, 1));
    int64_t first = m.capture.rx.first, next = m.capture.rx.next;
    sx7_put(cells, SX7A_RX_LINK, 1, 0x10);
    rx_write(&m, SX7A_RX_MODE, 0xf0);
    rx_write(&m, SX7A_RX_MODE, 0xb0);
    receiver_tick(&m, next - 1);
    assert(sx7_get(cells, SX7A_RX_LINK, 1) == 0x10);
    receiver_tick(&m, next);
    assert(sx7_get(cells, SX7A_RX_LINK, 1) == 0x18);
    assert(m.capture.rx.first == first && m.capture.rx.edges == 3);
    assert(sx7_get(video, SX7A_RX_CLOCK, 4) == 0x18061 && !sx7_get(video, SX7A_RX_READ, 4));
    rx_write(&m, SX7A_RX_LINK, 8);
    rx_write(&m, SX7A_RX_MODE, 0xb0);
    receiver_tick(&m, m.capture.rx.next);
    assert(sx7_get(cells, SX7A_RX_LINK, 1) == 0x10);
    rx_write(&m, SX7A_RX_MODE, 0xf0);
    rx_write(&m, SX7A_RX_MODE, 0xb0);
    assert(m.capture.detect_pending);
    sx7_put(video, SX7A_CABLES, 4, 0);
    receiver_tick(&m, m.capture.rx.next);
    assert(!m.capture.detect_pending && !m.capture.rx.stable);
    assert(sx7_get(cells, SX7A_RX_LINK, 1) == 0x10);
}

static void check_source_connections(void)
{
    SX7Media m = {.registers = cells, .video = video};
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    /* Two PCs start together. Drop HDMI 1 HPD after 400 ms. Only its
     * filter should restart. HDMI 2 can start while deselected. Word
     * 0x60c4 shows each running source before the receiver locks. */
    sx7_put(video, SX7A_CABLES, 4, 3);
    sx7_put(video, SX7A_SOURCE(0), 4, 0x8061);
    sx7_put(video, SX7A_SOURCE(1), 4, 0x8010);
    sx7_put(cells, SX7A_RX_SELECT, 1, 2);
    sx7_put(video, SX7A_DDC_LINES, 4, 0x555);
    receiver_tick(&m, 0);
    sx7_put(video, SX7A_DDC_LINES, 4, 0x551);
    receiver_tick(&m, 400000000);
    assert(!m.capture.drive_at[2] && m.capture.drive_at[0] == 500000000);
    sx7_put(video, SX7A_DDC_LINES, 4, 0x555);
    receiver_tick(&m, 450000000);
    assert(!sx7_get(video, 0x60c4, 4));
    receiver_tick(&m, 510000000);
    assert(!m.capture.rx.requested && m.capture.drive_at[2] == 950000000);
    assert(sx7_get(video, 0x60c4, 4) == 1);
    sx7_put(cells, SX7A_RX_SELECT, 1, 0);
    receiver_tick(&m, 510000000);
    assert(m.capture.rx.requested == 0x8010 && !m.capture.rx.stable);
    receiver_tick(&m, 550000000);
    assert(sx7_get(video, SX7A_RX_CLOCK, 4) == 0x28010);
    sx7_put(cells, SX7A_RX_SELECT, 1, 2);
    receiver_tick(&m, 950000000);
    assert(!sx7_get(video, SX7A_RX_CLOCK, 4) && sx7_get(video, 0x60c4, 4) == 5);
    receiver_tick(&m, 990000000);
    assert(sx7_get(video, SX7A_RX_CLOCK, 4) == 0x18061);
    /* All four HPD and DDC outputs stay high, but only the profile
     * for HDMI 1 is unavailable. Slower profile publication must not
     * shorten the source filter or reuse an old capture. */
    sx7_put(video, SX7A_DDC_LINES, 4, 0xbff);
    receiver_tick(&m, 1000000000);
    assert(!sx7_get(video, SX7A_RX_CLOCK, 4) && !m.capture.rx.requested);
    assert(sx7_get(video, 0x60c4, 4) == 1);
    assert(!m.capture.drive_at[2] && m.capture.drive_at[0] == 500000000);
    const int64_t ready = INT64_C(33000000000);
    receiver_tick(&m, ready - 1);
    assert(!m.capture.rx.requested && !m.capture.drive_at[2]);
    sx7_put(video, SX7A_DDC_LINES, 4, 0xfff);
    receiver_tick(&m, ready);
    receiver_tick(&m, ready + SX7A_PLUG_NS - 1);
    assert(!m.capture.rx.requested && !sx7_get(video, SX7A_RX_CLOCK, 4));
    receiver_tick(&m, ready + SX7A_PLUG_NS);
    assert(m.capture.rx.requested == 0x8061 && !m.capture.rx.stable);
    receiver_tick(&m, ready + SX7A_PLUG_NS + 40000000);
    assert(sx7_get(video, SX7A_RX_CLOCK, 4) == 0x18061);
    /* A PC that stays connected but stops sending has no clock. */
    sx7_put(video, SX7A_SOURCE(1), 4, 0);
    receiver_tick(&m, ready + SX7A_PLUG_NS + 40000000);
    assert(m.capture.drive_at[0] && sx7_get(video, 0x60c4, 4) == 4);
    sx7_put(video, SX7A_CABLES, 4, 0);
    receiver_tick(&m, ready + SX7A_PLUG_NS + 40000001);
    assert(!m.capture.drive_at[2] && !m.capture.drive_at[0] && !m.capture.rx.stable);
    assert(!sx7_get(video, 0x60c4, 4));
}

static void check_capture_deadlines(void)
{
    const unsigned intc = 0x12340000;
    assert(sx7a_capture_register(intc + 0x120, intc));
    assert(sx7a_capture_register(SX7A_RX_SELECT, intc));
    assert(sx7a_capture_register(SX7A_RX_INFO, intc));
    assert(sx7a_capture_register(SX7A_RX_DATA + 13, intc));
    assert(sx7a_capture_register(SX7A_RX_N, intc));
    assert(sx7a_capture_register(SX7A_RX_CTS + 2, intc));
    assert(sx7a_capture_register(SX7A_RX_FREQ, intc));
    assert(sx7a_capture_register(SX7A_RX_FS, intc));
    assert(sx7a_capture_register(PROC_A + 0x64, intc));
    assert(sx7a_capture_register(PROC_A + 0x73, intc));
    assert(sx7a_capture_register(SX7A_CAP_ENABLE + 1, intc));
    assert(sx7a_capture_register(SX7A_CAP_CLEAR + 2, intc));
    assert(sx7a_capture_register(SX7A_CAP_STATUS + 3, intc));
    assert(!sx7a_capture_register(SX7A_DISPLAY_UART, intc));
    assert(!sx7a_capture_register(PANEL_CONTROL, intc));
    memset(video, 0, sizeof(video));
    memset(cells, 0, sizeof(cells));
    SX7Media m = { .registers = cells, .video = video };
    sx7_put(cells, SX7A_RX_SELECT, 1, 2);
    sx7_put(video, SX7A_DDC_LINES, 4, 0x444);
    sx7_put(video, SX7A_CABLES, 4, 1);
    sx7_put(video, SX7A_SOURCE(0), 4, 0x8010);
    receiver_tick(&m, 0);
    receiver_tick(&m, SX7A_PLUG_NS);
    int64_t lock = m.capture.rx.acquire;
    assert(lock > SX7A_PLUG_NS && !sx7a_capture_access(&m, lock - 1));
    sx7_put(cells, SX7A_RX_CONTROL, 1, 0x20);
    sx7_put(cells, SX7A_RX_INIT, 1, 0xc0);
    assert(sx7a_capture_access(&m, lock + 100000));
    assert(sx7_get(cells, SX7A_RX_INIT, 1) == 0xc0);
    assert(m.capture.rx.first == lock && m.capture.rx.edges == 1);
    assert(!panel_pending(&m) && !m.capture.rx.posted);
    /* A mask set after this first edge only applies to subsequent edges. */
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0x18380);
    receiver_tick(&m, lock + 200000);
    assert(!panel_pending(&m) && sx7_get(cells, SX7A_RX_INIT, 1) == 0xc1);
    int64_t next = m.capture.rx.next;
    assert(!sx7a_capture_access(&m, next - 1));
    assert(sx7a_capture_access(&m, next));
    assert(panel_pending(&m) == (1ULL << SX7A_CAP_IRQ));
    assert(sx7_get(cells, PROC_A + 0x64, 4) == (uint32_t)(next * 2 / 5));
    assert(panel_write(&m, SX7A_CAP_CLEAR + 1, 0xff));
    assert(panel_pending(&m) == (1ULL << SX7A_CAP_IRQ));
    assert(panel_write(&m, SX7A_CAP_CLEAR + 2, 0x83));
    receiver_tick(&m, next + 123456);
    assert(!panel_pending(&m) && m.capture.rx.cleared == 1);
    sx7_put(video, SX7A_CABLES, 4, 0);
    assert(!sx7a_capture_access(&m, m.capture.rx.next));
    assert(!panel_pending(&m) && !m.capture.rx.stable);
    assert(sx7_get(video, CAPTURE_MMIO, 4) == 2 && !sx7_get(video, PANEL_FRAMES, 4));
    assert(panel_write(&m, SX7A_CAP_ENABLE + 1, 0x83));
    assert(!panel_write(&m, SX7A_CAP_STATUS + 3, 0x83));
}

static void check_panel_deadlines(void)
{
    const unsigned intc = 0x12340000;
    const unsigned regs[] = {
        PANEL_CONTROL, PANEL_ENABLE, PANEL_TIMING, PANEL_STATUS, 0x19a00864, 0x19a00868, 0x19a0086c,
        PROC_A + 0x68, PROC_A + 0x6c, PROC_A + PROC_ENABLE, PROC_A + PROC_CLEAR, PROC_A + PROC_STATUS,
        PROC_A + 8, PROC_A + 0x14, PROC_A + 0x70, 0x19a00814, 0x19a00870,
        0x1500e878, 0x1500e890, PROC_B + 4, PROC_B + PROC_ENABLE, PROC_B + PROC_CLEAR, PROC_B + PROC_STATUS, PROC_A + 4,
        DETN_TIMING, DETN_CONTROL, DETN_STATUS, intc + 0x100, intc + 0x104, intc + 0x120, intc + 0x124
    };
    for (unsigned i = 0; i < sizeof(regs) / sizeof(*regs); ++i) {
        for (unsigned b = 0; b < 4; ++b) {
            assert(sx7a_panel_register(regs[i] + b, intc));
        }
    }
    assert(!sx7a_panel_register(SX7A_DISPLAY_UART, intc));
    assert(!sx7a_panel_register(PROC_B + 0x68, intc));
    assert(!sx7a_panel_register(SX7A_RX_SELECT, intc));
    assert(!sx7a_panel_register(intc + 0x128, intc));

    memset(video, 0, sizeof(video));
    memset(cells, 0, sizeof(cells));
    SX7Media m = { .registers = cells, .video = video };
    active = 0;
    assert(!sx7a_panel_access(&m, 0));
    assert(!sx7a_panel_access(&m, 16666666));
    assert(!sx7a_panel_access(&m, 16666667));
    /* Enabling output at the edge is too late for this frame. */
    active = 0x21;
    panel_tick(&m, 16700000);
    assert(!panel_pending(&m));
    assert(sx7a_panel_access(&m, 33333334));
    assert(panel_pending(&m) == PANEL_LINE);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == 13333333);
    sx7_put(cells, PROC_B + 4, 4, 0x10001);
    sx7_put(cells, PROC_B + PROC_ENABLE, 4, 0x100);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(sx7_get(cells, PANEL_STATUS, 4) == 0x2000);
    assert(sx7_get(video, PANEL_CLEARED, 4) == 0);
    assert(panel_write(&m, PANEL_CONTROL + 2, 0xff));
    assert(sx7_get(cells, PANEL_STATUS, 4) == 0x2000);
    assert(panel_write(&m, PANEL_CONTROL + 3, 0x20));
    panel_tick(&m, 33533334);
    assert(!panel_pending(&m));
    assert(sx7_get(video, PANEL_CLEARED, 4) == 1);
    panel_tick(&m, 50000000);
    assert(panel_pending(&m) == (PANEL_LINE | (1ULL << 31)));
    assert(sx7a_panel_access(&m, 100123456));
    assert(!sx7a_panel_access(&m, 100124456));
    assert(sx7_get(video, PANEL_FRAMES, 4) == 3);
    assert(sx7_get(video, PANEL_SKIPPED, 4) == 2);
    assert(sx7_get(video, PANEL_MMIO, 4) == 2);
    assert(sx7_get(video, PANEL_LATCHED, 4) == 1);
    assert(sx7_get(video, PANEL_TIME_MS, 4) == 100);
    assert(sx7_get(cells, PROC_A + 0x6c, 4) == 40000000);
    assert(m.panel.next == 116666667);
    sx7_put(cells, DETN_STATUS, 1, 0x15);
    assert(panel_write(&m, DETN_CONTROL + 2, 0x08));
    assert(sx7_get(cells, DETN_STATUS, 1) == 0x11);
    assert(panel_write(&m, PROC_B + PROC_CLEAR + 1, 1));
    assert(sx7_get(cells, PROC_B + PROC_STATUS, 1) == 1);
    assert(panel_write(&m, PROC_B + PROC_CLEAR, 1));
    assert(!sx7_get(cells, PROC_B + PROC_STATUS, 1));
}

/* Capture and output use one counter, each latched on its own boundary.
 * At 10.75 s both reads have wrapped. The last 50 Hz source edge was at
 * 10.74 s, while the 60 Hz output has just reached a new frame. */
static void check_video_stamps(void)
{
    const int64_t first = INT64_C(10700000000);
    const int64_t later = first + 50000000;
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = { .registers = cells, .video = video, .panel.next = first };
    SX7Receiver *rx = &m.capture.rx;
    rx->stable = 0x801f; /* 1080p50 */
    rx->next = first;
    active = 1;
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0x8300);
    assert(sx7a_edge(rx, first));
    sx7a_capture_edge(&m, rx->last);
    assert(panel_frame(&m, first));
    uint32_t start = sx7_get(cells, PROC_A + 0x64, 4);
    assert(start == 4280000000u && sx7_get(cells, PROC_A + 0x68, 4) == start);

    assert(sx7a_edge(rx, later) && rx->edges == 3);
    sx7a_capture_edge(&m, rx->last);
    assert(panel_frame(&m, later));
    assert(sx7_get(cells, PROC_A + 0x64, 4) - start == 16000000u);
    assert(sx7_get(cells, PROC_A + 0x68, 4) - start == 20000000u);
    assert(sx7_get(cells, PROC_A + 0x6c, 4) - start == 20000000u);
    for (unsigned reg = 0x19a00864; reg <= 0x19a0086c; reg += 4) {
        assert(sx7_get(cells, reg, 4) - start == 20000000u);
    }
}

/* Profile 488 requests 2200 × 5682 at the 300 MHz processor and
 * 2208 × 1401 at the 148.5 MHz panel for this 24 Hz input. */
static void check_independent_edges(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = { .registers = cells, .video = video };
    const uint64_t processor = 1ULL << 27;
    const uint32_t a = (5681u << 16) | 2199u;
    const uint32_t p = (1400u << 16) | 2207u;
    SX7Receiver *rx = &m.capture.rx;
    rx->stable = 0x8020;
    active = 1;
    pll[0] = 98;
    pll[1] = 16;
    sx7_put(cells, PROC_A + 4, 4, 1);
    sx7_put(cells, PROC_A + 8, 4, a);
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0x900);
    sx7_put(cells, PANEL_TIMING, 4, p);
    sx7_put(cells, PANEL_RASTER + 0x14, 4, 1u << 16);
    uint64_t proc, panel;
    assert(!sx7a_scan_program(&m, &proc, &panel));  /* no capture yet */
    assert(sx7a_edge(rx, 0));
    assert(sx7a_scan_program(&m, &proc, &panel));
    assert(proc == 12375396000ULL && panel == 6186816000ULL);
    assert(panel_frame(&m, 0));
    assert(sx7_get(video, PANEL_RATES, 4) == ((23999u << 16) | 48005u));
    assert(sx7_get(cells, PROC_A + 0x70, 4) == 5681);
    assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == 2802);
    assert(panel_pending(&m) == (processor | PANEL_LINE));
    control(&m, PROC_A + PROC_CLEAR, 9);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(!panel_pending(&m));
    assert(m.panel.next == 20831031 && m.processor.next == 41668000);

    /* Twice as many panel frames. The intervening interrupt must leave
     * both the processor output and panel input stamps alone. */
    assert(!sx7a_panel_access(&m, 20831030));
    assert(sx7a_panel_access(&m, 20831031));
    assert(panel_pending(&m) == PANEL_LINE);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(sx7a_panel_access(&m, 41668000 - 1));
    assert(panel_pending(&m) == PANEL_LINE);
    assert(!sx7_get(cells, PROC_A + 0x68, 4) && !sx7_get(cells, PANEL_RASTER + 0x64, 4));
    uint32_t output = sx7a_video_stamp(41662061);
    assert(sx7_get(cells, PANEL_RASTER + 0x68, 4) == output);
    assert(sx7_get(cells, PANEL_RASTER + 0x6c, 4) == output);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(sx7a_panel_access(&m, 41668000));
    assert(panel_pending(&m) == processor);
    uint32_t stamp = sx7a_video_stamp(41668000);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == stamp);
    assert(sx7_get(cells, PROC_A + 0x6c, 4) == stamp);
    assert(sx7_get(cells, PANEL_RASTER + 0x64, 4) == stamp);
    assert(sx7_get(cells, PANEL_RASTER + 0x68, 4) == output);
    assert(sx7_get(video, PANEL_FRAMES, 4) == 3 && sx7_get(video, PANEL_MMIO, 4) == 2);
    control(&m, PROC_A + PROC_CLEAR, 9);

    /* A changed panel period applies after the current deadline. Neither
     * this write nor a masked processor event moves the other clock. */
    int64_t due = m.panel.next;
    sx7_put(cells, PANEL_TIMING, 4, p + 65536);
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0);
    assert(!panel_frame(&m, due - 1) && panel_frame(&m, due));
    assert(m.panel.next == 83338990 && m.processor.next == 83336000);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(panel_frame(&m, m.processor.next));
    assert(!panel_pending(&m) && sx7_get(video, PANEL_FRAMES, 4) == 4);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(83336000));

    /* Fallback on loss of signal. Preserve phase and stop publishing
     * a measured input period. */
    rx->stable = 0;
    due = m.panel.next;
    assert(panel_frame(&m, due));
    assert(!m.processor.period && m.panel.period == SX7A_SCAN_60);
    assert(!sx7_get(cells, PROC_A + 0x70, 4) && !sx7_get(cells, PANEL_RASTER + 0x70, 4));
    assert(sx7_get(video, PANEL_RATES, 4) == 60000);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(due));
    assert(!panel_frame(&m, due + 16000000));

    /* Acquire between shared frames. Phase the first processor output
     * to capture, then run at its own slightly different frequency. */
    *rx = (SX7Receiver){ .stable = 0x8020, .next = due + 2000000 };
    assert(sx7a_edge(rx, m.panel.next));
    assert(panel_frame(&m, m.panel.next) == (PANEL_EDGE | PROC_EDGE));
    assert(m.processor.last == due + 2000000 && m.processor.next == rx->last + 41668000);
    assert(m.processor.next > rx->next && m.processor.last < m.panel.last);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(rx->last));

    /* A capture already covered by a shared frame must not be posted
     * again, even if the PLL becomes eligible on the next panel frame. */
    pll[0] = 97;
    due = m.panel.next;
    assert(panel_frame(&m, due) == PANEL_EDGE);
    assert(!m.processor.period);
    pll[0] = 98;
    *rx = (SX7Receiver){ .stable = 0x8020, .next = due - 1 };
    assert(sx7a_edge(rx, due));
    assert(panel_frame(&m, m.panel.next) == PANEL_EDGE);
    assert(m.processor.next == rx->next && m.processor.period == proc);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(due));
    assert(sx7a_edge(rx, m.processor.next));
    assert(panel_frame(&m, rx->last) & PROC_EDGE);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(rx->last));

    rx->stable = 0x8010;
    assert(sx7a_scan_program(&m, &proc, &panel));
    const uint32_t unsupported[] = {
        0x8005, 0x8105, 0x8006, 0x8106, 0x8007, 0x8015, 0x8016, 0x803f, 0x8061,
        0x8086, 0x808a, 0x808b, 0x8091, 0x8092, 0x80f0, 0x80f1
    };
    for (unsigned i = 0; i < sizeof(unsupported) / sizeof(*unsupported); i++) {
        rx->stable = unsupported[i];
        assert(!sx7a_scan_program(&m, &proc, &panel));
    }
    rx->stable = 0x8110;
    pll[0] = 97;
    assert(!sx7a_scan_program(&m, &proc, &panel));
    pll[0] = 98;
    pll[1] = 0;
    assert(!sx7a_scan_program(&m, &proc, &panel));
    pll[1] = 16;
    const unsigned regs[] = {PROC_A + 4, PROC_A + 8, PROC_A + 0x14,
                             PANEL_TIMING, PANEL_RASTER + 0x14};
    for (unsigned i = 0; i < sizeof(regs) / sizeof(*regs); ++i) {
        uint32_t old = sx7_get(cells, regs[i], 4);
        sx7_put(cells, regs[i], 4, i == 0 ? 0 : old ^ (1u << 9));
        assert(!sx7a_scan_program(&m, &proc, &panel));
        sx7_put(cells, regs[i], 4, old);
        assert(sx7a_scan_program(&m, &proc, &panel));
    }

    /* The processor switches from the long film period to 2,273
     * lines. After two more frames under the new setting, the panel's
     * input measurement must describe the latest completed interval. */
    sx7_put(cells, PROC_A + 8, 4, (2272u << 16) | 2199u);
    due = m.processor.next;
    int64_t late = due + 40000000;
    assert(panel_frame(&m, late) == (PANEL_EDGE | PROC_EDGE));
    assert(m.processor.last == due + 33337334);
    assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == 1121);
    assert(!panel_frame(&m, late));

    /* On the stock converter path the main HDMI receiver can keep
     * capturing behind HDMI 5. These totals also pass the 1080p checks.
     * An unused cable must not steer the display clock or line counters. */
    sx7_put(video, SX7A_FRC_SOURCE, 4, 6);
    sx7_put(cells, PROC_A + 8, 4, (2340u << 16) | 2199u);
    sx7_put(cells, PANEL_TIMING, 4, (1136u << 16) | 2207u);
    sx7_put(cells, PANEL_RASTER + 0x14, 4, 0);
    assert(!sx7a_scan_program(&m, &proc, &panel));
    due = m.panel.next;
    assert(panel_frame(&m, due) == PANEL_EDGE);
    assert(!m.processor.period && m.panel.period == SX7A_SCAN_60);
    assert(!sx7_get(cells, PROC_A + 0x70, 4) && !sx7_get(cells, PANEL_RASTER + 0x70, 4));
    assert(sx7_get(video, PANEL_RATES, 4) == 60000);
    const uint32_t background[] = {0, 0x8020, 0x801f};
    for (unsigned i = 0; i < sizeof(background) / sizeof(*background); ++i) {
        rx->stable = background[i];
        assert(panel_frame(&m, m.panel.next) == PANEL_EDGE);
        assert(!m.processor.period && sx7_get(video, PANEL_RATES, 4) == 60000);
    }
    sx7_put(video, SX7A_FRC_SOURCE, 4, 5);
    sx7_put(cells, PROC_A + 8, 4, (2726u << 16) | 2199u);
    sx7_put(cells, PANEL_TIMING, 4, (1344u << 16) | 2207u);
    *rx = (SX7Receiver){ .stable = 0x801f, .next = m.panel.next };
    assert(sx7a_edge(rx, m.panel.next));
    assert(panel_frame(&m, m.panel.next) == (PANEL_EDGE | PROC_EDGE));
    assert(sx7_get(cells, PROC_A + 0x70, 4) == 2727);
    assert(sx7_get(video, PANEL_RATES, 4) >> 16 == 50005);
}

/* The tested progressive PC, SD and 720p paths feed the same clocks as
 * 1080p. VIC 1 at 25.175 MHz falls just short of 2275 upstream lines,
 * while VIC 2 at 27 MHz reaches that count. Both round to 59.94 Hz. */
static void check_progressive_rates(void)
{
    static const struct {
        uint32_t word, rows, lines, input_count, panel_count;
    } inputs[] = {
        {0x8001, 2275, 1122, 2274, 1122}, {0x8101, 2273, 1121, 2272, 1121},
        {0x8089, 2261, 1115, 2260, 1115}, {0x8090, 2273, 1121, 2272, 1121},
        {0x8002, 2275, 1122, 2275, 1122}, {0x8102, 2273, 1121, 2272, 1121},
        {0x8003, 2275, 1122, 2275, 1122}, {0x8103, 2273, 1121, 2272, 1121},
        {0x8011, 2727, 1345, 2727, 1344}, {0x8012, 2727, 1345, 2727, 1344},
        {0x8004, 2273, 1121, 2272, 1121}, {0x8104, 2275, 1122, 2275, 1122},
        {0x8013, 2727, 1345, 2727, 1344},
    };
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    active = 1;
    pll[0] = 98;
    pll[1] = 16;
    sx7_put(video, SX7A_FRC_SOURCE, 4, 5);
    sx7_put(cells, PROC_A + 4, 4, 1);
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        SX7Media m = { .registers = cells, .video = video };
        m.capture.rx.stable = inputs[i].word;
        assert(sx7a_edge(&m.capture.rx, 0));
        unsigned rows = inputs[i].rows, lines = inputs[i].lines;
        sx7_put(cells, PROC_A + 8, 4, ((rows - 1) << 16) | 2199);
        sx7_put(cells, PANEL_TIMING, 4, ((lines - 1) << 16) | 2207);
        assert(panel_frame(&m, 0) == (PANEL_EDGE | PROC_EDGE));
        assert(sx7_get(cells, PROC_A + 0x70, 4) == inputs[i].input_count);
        assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == inputs[i].panel_count);
        assert(m.processor.next == (rows * 2200LL * 10 + 2) / 3);
        assert(m.panel.next == (lines * 2208LL * 2000 + 296) / 297);
    }
}

static void raster(unsigned reg, uint32_t value)
{
    memcpy(scanout + reg, &value, sizeof(value));
}

/* Decoded video raises the capture events on its own field clock. The
 * display core's lock code depends on them, so check that a selected and
 * running channel posts every field, that a late poll keeps the phase, and
 * that nothing else can post one. */
static void check_decoder_edges(void)
{
    const uint64_t input = 1ULL << SX7A_CAP_IRQ;
    const int64_t period = 41666666; /* 2750 x 1125 at 74.25 MHz */
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    memset(scanout, 0, sizeof(scanout));
    SX7Media m = { .registers = cells, .video = video };
    active = 0;
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0x18380);
    sx7_put(cells, SX7A_CAP_ROUTE, 4, 0x12110012);
    panel_tick(&m, 1000);
    assert(!m.feed.next); /* The guest has not started the channel. */
    raster(MPD_COLUMNS, 2750);
    raster(MPD_ROWS, 1125);
    raster(MPD_FAMILY, 1);
    raster(MPD_SHIFT, 1);
    raster(MPD_START, MPD_RUN);
    panel_tick(&m, 2000);
    int64_t first = 2000 + period;
    assert(m.feed.next == first && !panel_pending(&m));
    SX7Media idle = {.feed.next = first};
    assert(sx7a_panel_deadline(&idle, 2000, first + 5) == first);

    /* A read just before the edge sees nothing. One at the edge does. */
    assert(!sx7a_capture_access(&m, first - 1) && !panel_pending(&m));
    assert(sx7a_capture_access(&m, first) && panel_pending(&m) == input);
    assert(sx7_get(cells, SX7A_CAP_STATUS, 4) == 0x83000000);
    assert(sx7_get(cells, PROC_A + 0x64, 4) == sx7a_video_stamp(first));
    assert(!sx7a_capture_access(&m, first));
    control(&m, SX7A_CAP_CLEAR, 0x830000);
    assert(!panel_pending(&m) && !m.capture.rx.posted && !m.capture.rx.cleared);

    /* Three fields pass before the next poll. One event, same phase. */
    int64_t late = first + 3 * period + 700;
    panel_tick(&m, late);
    assert(m.feed.last == late - 700 && m.feed.next == late - 700 + period);
    assert(sx7_get(cells, PROC_A + 0x64, 4) == sx7a_video_stamp(late - 700));
    control(&m, SX7A_CAP_CLEAR, 0x830000);

    /* The driver masks the events. The clock runs on without a latch. */
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0);
    panel_tick(&m, m.feed.next);
    assert(!sx7_get(cells, SX7A_CAP_STATUS, 4));
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0x18380);
    assert(!panel_pending(&m));

    /* A locked cable is not the input while decoded video is. */
    int64_t now = m.feed.last;
    m.capture.rx.stable = 0x8020;
    m.capture.rx.next = now + 10;
    assert(sx7a_edge(&m.capture.rx, now + 10));
    sx7a_capture_edge(&m, m.capture.rx.last);
    assert(!panel_pending(&m) && !m.capture.rx.posted);

    /* Another route stops the decoder's edges and lets the cable post. */
    sx7_put(cells, SX7A_CAP_ROUTE, 4, 0x12140012);
    assert(!sx7a_feed_post(&m, m.feed.next) && !m.feed.next);
    sx7a_capture_edge(&m, now + 20);
    assert(panel_pending(&m) == input && m.capture.rx.posted == 1);
}

int main(void)
{
    SX7Media pending = {.panel.next = 300, .processor.next = 200};
    assert(sx7a_panel_deadline(&pending, 10, 120) == 120);
    assert(sx7a_panel_deadline(&pending, 10, 400) == 200);
    pending.capture.rx.acquire = 150;
    assert(sx7a_panel_deadline(&pending, 10, 400) == 150);
    pending.capture.rx = (SX7Receiver){.stable = 16, .next = 101};
    assert(sx7a_panel_deadline(&pending, 10, 400) == 101);
    assert(sx7a_panel_deadline(&pending, 200, 400) == 300);
    assert(sx7a_console_status(0x68) == 0x04400068);
    assert(sx7a_console_status(0xffffffff) == 0x0440ffff);
    SX7Media m = { .registers = cells, .video = video };
    /* The stock receiver routine must finish even with no active scanout.
     * Check every unrelated command, disabled state, adjacent bytes and
     * a second input switch. Don't manufacture a picture or an interrupt. */
    m.panel.next = 5;
    sx7_put(cells, SX7A_RX_INIT - 3, 4, 0xc0123456);
    panel_tick(&m, 1);
    assert(sx7_get(cells, SX7A_RX_INIT, 1) == 0xc0);
    sx7_put(cells, SX7A_RX_CONTROL, 1, 0xa0);
    for (unsigned i = 0; i < 256; i++) {
        sx7_put(cells, SX7A_RX_INIT, 1, i);
        panel_tick(&m, 2);
        assert(sx7_get(cells, SX7A_RX_INIT, 1) == (i == 0xc0 ? 0xc1 : i));
    }
    sx7_put(cells, SX7A_RX_INIT, 1, 0xc0);
    panel_tick(&m, 3);
    assert(sx7_get(cells, SX7A_RX_INIT - 3, 4) == 0xc1123456);
    assert(sx7_get(cells, SX7A_RX_CONTROL, 1) == 0xa0);
    /* HDMI 5 terminates at the converter. Preserve the switch's high
     * nibble and leave the source selected by the guest alone. */
    const unsigned pins[] = {4, 1, 2, 8, 0};
    sx7_put(cells, SX7A_RX_SENSE, 1, 0xb0);
    sx7_put(cells, SX7A_RX_SELECT, 1, 2);
    for (unsigned mask = 0; mask < 32; ++mask) {
        unsigned expected = 0xb0;
        for (unsigned i = 0; i < 5; ++i) {
            if (mask & (1u << i)) {
                expected |= pins[i];
            }
        }
        sx7_put(video, SX7A_CABLES, 4, mask | 0xff00);
        panel_tick(&m, 4);
        assert(sx7_get(cells, SX7A_RX_SENSE, 1) == expected);
        assert(sx7_get(cells, SX7A_RX_SELECT, 1) == 2);
    }
    sx7a_monitor_hpd(&m, 0x92);
    sx7a_monitor_hpd(&m, 0x90);
    sx7a_monitor_hpd(&m, 0x95);
    sx7a_monitor_hpd(&m, 0xa0);
    assert(sx7_get(video, SX7A_HPD_LINES, 4) == 0x504);
    assert(panel_pending(&m) == 0);
    m.panel = (SX7Scan){0};
    assert(!panel_ack_register(DETN_STATUS) && !panel_ack_register(DETN_TIMING));
    control(&m, DETN_CONTROL, 0x10015);
    sx7_put(cells, DETN_TIMING, 4, 0x0112c896);
    panel_tick(&m, 0);
    assert(panel_pending(&m) == 0);
    active = 1;
    sx7_put(cells, DETN_TIMING, 4, 0x01120000);
    panel_tick(&m, 16666667);
    assert(panel_pending(&m) == PANEL_LINE);
    sx7_put(cells, DETN_TIMING, 4, 0x0112c896);
    panel_tick(&m, 33333333);
    assert(panel_pending(&m) == PANEL_LINE);
    /* An unrelated status byte must survive capture and clear. */
    sx7_put(cells, DETN_STATUS, 4, 0xf0a50100);
    panel_tick(&m, 33533334);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == 13333333);
    assert(sx7_get(cells, 0x19a00864, 4) == 13333333);
    assert(m.panel.next == 50000000);
    assert(panel_pending(&m) == (DETN_LINE | PANEL_LINE));
    assert(sx7_get(cells, DETN_STATUS, 4) == 0xf0a50115);
    control(&m, DETN_CONTROL, 0x10015 | (1u << 17));
    assert(sx7_get(cells, DETN_STATUS, 1) == 0x14);
    control(&m, DETN_CONTROL, 0x10001);
    assert(panel_pending(&m) == PANEL_LINE);
    panel_tick(&m, 50000000);
    assert(panel_pending(&m) == (DETN_LINE | PANEL_LINE));
    control(&m, DETN_CONTROL, 0x10015 | (0x15u << 17));
    assert(panel_pending(&m) == PANEL_LINE);
    assert(sx7_get(cells, DETN_STATUS, 4) == 0xf0a50100);
    control(&m, DETN_CONTROL, 0x15);
    panel_tick(&m, 66666667);
    assert(panel_pending(&m) == PANEL_LINE);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(panel_pending(&m) == 0);
    check_timings();
    check_capture();
    check_redetection();
    check_source_connections();
    check_capture_deadlines();
    check_panel_deadlines();
    check_hdmi_audio();
    check_video_stamps();
    check_independent_edges();
    check_progressive_rates();
    check_decoder_edges();
    return 0;
}
