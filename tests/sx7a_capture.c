/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the picture that reaches the M60-D1's display processor.
 *
 * Covers the HDMI 1-4 receiver (hardware/lumo-receiver.h) from the plug to a
 * locked source with its measurements, packets and sound, and the capture
 * events of a cable or of decoded video (hardware/lumo-feed.h). All sources
 * are synthetic and time is a number of nanoseconds. What the panel makes of
 * such an input is in sx7a_panel.c. */
#include "sx7a_display.h"

/* The stock receiver routine must finish even with no active scanout.
 * Check every unrelated command, disabled state, adjacent bytes and
 * a second input switch. Don't manufacture a picture or an interrupt. */
static void check_receiver_setup(void)
{
    SX7Media m = { .registers = cells, .video = video };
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
}

static unsigned counter(unsigned reg)
{
    return (sx7_get(cells, reg, 1) << 8) | sx7_get(cells, reg + 1, 1);
}

/* Where the display firmware expects the first pixel and the first row
 * behind the end of the sync pulses: the back porches. */
static bool porches(unsigned column, unsigned row)
{
    unsigned blank = (sx7_get(cells, SX7A_RX_SIZE + 11, 1) & 15) << 8 | sx7_get(cells, SX7A_RX_SIZE + 12, 1);
    unsigned front = counter(SX7A_RX_SIZE + 14) & 0xfff, sync = counter(SX7A_RX_SIZE + 8) & 0xfff;
    unsigned start = (sx7_get(cells, SX7A_RX_SIZE + 14, 1) & 16) << 3 | (sx7_get(cells, SX7A_RX_SIZE + 16, 1) & 127);
    return blank - sync - front == column && start - sx7_get(cells, SX7A_RX_SIZE + 10, 1) == row;
}

static void check_timings(void)
{
    const unsigned counts[] = {171, 153, 153, 153, 135, 0};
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
        assert(porches(148, 36));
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
        assert(porches(148, 72));           /* pairs of pixels, twice 148 */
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

/* A source with HDCP 1.4 needs the receiver's keys loaded and enabled. One
 * with HDCP 2.2 needs the firmware to read its whole message. */
static void check_hdcp(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = { .registers = cells, .video = video };
    const uint32_t lock = 2u << 16 | 0x8010, state = SX7A_HDCP + 4 + 4;
    const int64_t second = 1000000000;
    hdcp_tick(&m, lock, 0);
    assert(!sx7_get(video, state, 4));
    sx7_put(video, SX7A_HDCP, 4, 1u << 8);
    hdcp_tick(&m, lock, 1);
    assert(sx7_get(video, state, 4) == (HDCP_ASKED | 1u << 8));
    hdcp_tick(&m, lock, second);
    assert((sx7_get(video, state, 4) & 255) == HDCP_FAILED);
    sx7_put(cells, SX7A_RX_INIT, 1, 0xc1);
    sx7_put(cells, SX7A_RX_CONTROL, 1, 0x20);
    hdcp_tick(&m, lock, 3 * second);
    assert(sx7_get(video, state, 4) == (HDCP_ASKED | 2u << 8));
    hdcp_tick(&m, lock, 4 * second);
    assert((sx7_get(video, state, 4) & 255) == HDCP_ANSWERED);
    sx7_put(cells, SX7A_RX_CONTROL, 1, 0);
    hdcp_tick(&m, lock, 7 * second);
    assert((sx7_get(video, state, 4) & 255) == HDCP_FAILED);

    sx7_put(video, SX7A_HDCP, 4, 2u << 8);
    hdcp_tick(&m, lock, 8 * second);
    assert((sx7_get(video, state, 4) & 255) == HDCP_ASKED && !sx7_get(cells, HDCP_RECEIVED, 1));
    sx7_put(cells, HDCP_CONTROL, 1, 4);
    hdcp_tick(&m, lock, 8 * second + 1);
    assert(sx7_get(cells, HDCP_RECEIVED, 1) == 1 && sx7_get(cells, HDCP_LENGTH, 1) == 12);
    sx7_put(cells, HDCP_RECEIVED, 1, sx7a_receiver_write(&m, HDCP_RECEIVED, 1));
    assert(!sx7_get(cells, HDCP_RECEIVED, 1));
    for (unsigned i = 0; i < 12; ++i) {
        assert((sx7_get(video, state, 4) & 255) == HDCP_ASKED);
        assert(sx7a_packet_read(&m, HDCP_DATA, 0xee) == hdcp_init[i]);
    }
    assert((sx7_get(video, state, 4) & 255) == HDCP_ANSWERED);
    hdcp_tick(&m, lock, 20 * second);
    assert((sx7_get(video, state, 4) & 255) == HDCP_ANSWERED);
    hdcp_tick(&m, 0, 21 * second);
    assert(!sx7_get(video, state, 4));
}

/* HDR10 changes the clock, the depth code and the InfoFrames. DVI has none. */
static void check_format(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = { .registers = cells, .video = video };
    SX7Capture *c = &m.capture;
    const uint32_t hd = 0x8010, uhd = 0x8061;
    assert(sx7a_link_hz(hd, SX7A_FORMAT_HDR10) == 185625000);
    assert(sx7a_link_hz(hd | 1u << 9, SX7A_FORMAT_HDR10) == 148500000);
    assert(format_select(c, SX7A_FORMAT_HDMI, uhd) == uhd);
    c->rx.stable = hd;
    assert(!format_select(c, SX7A_FORMAT_HDR10, uhd) && !c->rx.stable);
    assert(format_select(c, SX7A_FORMAT_HDR10, uhd | 3u << 9) == (uhd | 3u << 9));

    c->rx.stable = hd;
    c->measured = 1u << 16 | hd;
    sx7a_measure(&m, hd);
    uint8_t sum = 0, packet[sizeof(format_hdr)];
    for (unsigned i = 0; i < sizeof(c->avi); ++i) {
        sum += c->avi[i];
    }
    assert(!sum && c->avi[5] >> 6 == 3 && (c->avi[6] >> 4 & 7) == 6);
    format_edge(&m);
    assert(sx7_get(cells, SX7A_RX_DEPTH, 1) >> 4 == 5);
    assert(sx7_get(cells, SX7A_RX_CONTROL_EVENTS, 1) == SX7A_RX_CONTROL_NEW && !sx7_get(cells, SX7A_RX_HDR, 1));
    sx7_put(cells, SX7A_RX_HDR_TYPE, 1, 0x87);
    format_edge(&m);
    for (unsigned i = 0; i < sizeof(packet); ++i) {
        assert(!sx7_get(video, SX7A_FORMAT_READ, 4));
        packet[i] = sx7a_packet_read(&m, SX7A_RX_HDR + i, sx7_get(cells, SX7A_RX_HDR + i, 1));
        sum += packet[i];
    }
    assert(!sum && !memcmp(packet, format_hdr, sizeof(packet)));
    assert(sx7_get(video, SX7A_FORMAT_READ, 4) == c->measured);

    /* HLG on the same clock keeps the lock. The new InfoFrame waits to be read. */
    assert(format_select(c, SX7A_FORMAT_HLG, hd) == hd && c->rx.stable == hd);
    format_edge(&m);
    sum = 0;
    for (unsigned i = 0; i < sizeof(packet); ++i) {
        sum += sx7_get(cells, SX7A_RX_HDR + i, 1);
    }
    assert(!sum && sx7_get(cells, SX7A_RX_HDR + 4, 1) == 3 && !sx7_get(video, SX7A_FORMAT_READ, 4));
    /* Plain 4:4:4 has another clock than HDR, plain 4:2:2 has the same. */
    format_select(c, SX7A_FORMAT_HDMI, hd);
    assert(!c->rx.stable);
    c->rx.stable = hd | 1u << 9;
    format_select(c, SX7A_FORMAT_HDR10, hd | 1u << 9);
    assert(c->rx.stable && c->avi[5] >> 6 == 3);

    format_select(c, SX7A_FORMAT_DVI, hd);
    c->rx.stable = hd;
    c->detect_pending = true;
    sx7a_measure(&m, hd);
    sx7_put(cells, SX7A_RX_LINK, 1, 0);
    sx7_put(cells, SX7A_RX_INFO, 1, 0);
    sx7a_capture_edge(&m, 0);
    assert(sx7_get(cells, SX7A_RX_LINK, 1) == SX7A_RX_DVI && !sx7_get(cells, SX7A_RX_INFO, 1) && !c->avi[0]);
    assert(!sx7_get(cells, SX7A_RX_DEPTH, 1) && !sx7_get(cells, SX7A_RX_HDR, 1));
}

int main(void)
{
    check_receiver_setup();
    check_timings();
    check_capture();
    check_redetection();
    check_source_connections();
    check_capture_deadlines();
    check_hdmi_audio();
    check_decoder_edges();
    check_hdcp();
    check_format();
    return 0;
}
