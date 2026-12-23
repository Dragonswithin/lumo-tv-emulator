/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the frames of the M60-D1's display processor and panel.
 *
 * Covers their interrupts and time stamps, the two clocks that follow the
 * rasters of the stock firmware for HDMI and decoded video, and the shared
 * 60 Hz clock of every other case. The ARM's mixer and its IRQ 116 only take
 * the panel's period from here (sx7a_vsync.c). How a picture arrives is in
 * sx7a_capture.c. */
#include "sx7a_display.h"

/* The exact period for the ARM's mixer, in the unit of SX7Scan. */
static uint64_t published(void)
{
    uint64_t period;
    memcpy(&period, video + PANEL_PERIOD, sizeof(period));
    return period;
}

/* The rates for the board monitor, in thousandths of a hertz. */
static bool rates(uint32_t processor, uint32_t panel)
{
    return sx7_get(video, PANEL_RATES, 4) == processor && sx7_get(video, PANEL_RATES + 4, 4) == panel;
}

/* The media engine wakes for the next edge of the processor, the panel or
 * the receiver. sx7a_capture.c checks this for decoded video. */
static void check_wakeups(void)
{
    SX7Media pending = {.panel.next = 300, .processor.next = 200};
    assert(sx7a_panel_deadline(&pending, 10, 120) == 120);
    assert(sx7a_panel_deadline(&pending, 10, 400) == 200);
    pending.capture.rx.acquire = 150;
    assert(sx7a_panel_deadline(&pending, 10, 400) == 150);
    pending.capture.rx = (SX7Receiver){.stable = 16, .next = 101};
    assert(sx7a_panel_deadline(&pending, 10, 400) == 101);
    assert(sx7a_panel_deadline(&pending, 200, 400) == 300);
}

/* The display firmware polls its console before every character. It must
 * always find room, whatever the control word says. */
static void check_console(void)
{
    assert(sx7a_console_status(0x68) == 0x04400068);
    assert(sx7a_console_status(0xffffffff) == 0x0440ffff);
}

/* Input 30 of the interrupt controller. The three timing events that the
 * display firmware enables arrive with the panel's frame, but only while both
 * halves of their timing word are set. */
static void check_timing_events(void)
{
    SX7Media m = { .registers = cells, .video = video };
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
    SX7Input in;
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));  /* no capture yet */
    assert(sx7a_edge(rx, 0));
    assert(sx7a_scan_program(&m, &in, &proc, &panel));
    assert(proc == 12375396000ULL && panel == 6186816000ULL);
    assert(!published() && panel_frame(&m, 0) && published() == panel);
    assert(rates(23999, 48005));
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
    assert(published() == panel + 2208 * 2000);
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
    assert(rates(0, 60000) && published() == SX7A_SCAN_60);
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
    assert(sx7a_scan_program(&m, &in, &proc, &panel));
    const uint32_t unsupported[] = {
        0x8005, 0x8105, 0x8006, 0x8106, 0x8007, 0x8015, 0x8016, /* interlaced */
        0x8086, 0x808a, 0x808b, 0x8091, 0x8092 /* 70 to 75 Hz */
    };
    for (unsigned i = 0; i < sizeof(unsupported) / sizeof(*unsupported); i++) {
        rx->stable = unsupported[i];
        assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    }
    rx->stable = 0;
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    rx->stable = 0x8110;
    pll[0] = 97;
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    pll[0] = 98;
    pll[1] = 0;
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    pll[1] = 16;
    const unsigned regs[] = {PROC_A + 4, PROC_A + 8, PROC_A + 0x14,
                             PANEL_TIMING, PANEL_RASTER + 0x14};
    for (unsigned i = 0; i < sizeof(regs) / sizeof(*regs); ++i) {
        uint32_t old = sx7_get(cells, regs[i], 4);
        sx7_put(cells, regs[i], 4, i == 0 ? 0 : old ^ (1u << 9));
        assert(!sx7a_scan_program(&m, &in, &proc, &panel));
        sx7_put(cells, regs[i], 4, old);
        assert(sx7a_scan_program(&m, &in, &proc, &panel));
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
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    due = m.panel.next;
    assert(panel_frame(&m, due) == PANEL_EDGE);
    assert(!m.processor.period && m.panel.period == SX7A_SCAN_60);
    assert(!sx7_get(cells, PROC_A + 0x70, 4) && !sx7_get(cells, PANEL_RASTER + 0x70, 4));
    assert(rates(0, 60000));
    const uint32_t background[] = {0, 0x8020, 0x801f};
    for (unsigned i = 0; i < sizeof(background) / sizeof(*background); ++i) {
        rx->stable = background[i];
        assert(panel_frame(&m, m.panel.next) == PANEL_EDGE);
        assert(!m.processor.period && rates(0, 60000));
    }
    sx7_put(video, SX7A_FRC_SOURCE, 4, 5);
    sx7_put(cells, PROC_A + 8, 4, (2726u << 16) | 2199u);
    sx7_put(cells, PANEL_TIMING, 4, (1344u << 16) | 2207u);
    *rx = (SX7Receiver){ .stable = 0x801f, .next = m.panel.next };
    assert(sx7a_edge(rx, m.panel.next));
    assert(panel_frame(&m, m.panel.next) == (PANEL_EDGE | PROC_EDGE));
    assert(sx7_get(cells, PROC_A + 0x70, 4) == 2727);
    assert(rates(50005, 50004));
}

/* The firmware moves a new film into phase in one step: a single processor
 * frame of up to twice the usual length. The clock must run that frame
 * after the one in progress, keep counting the input's lines and leave the
 * panel's clock alone. */
static void check_phase_step(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = { .registers = cells, .video = video };
    SX7Receiver *rx = &m.capture.rx;
    rx->stable = 0x8020; /* 24 Hz */
    active = 1;
    pll[0] = 98;
    pll[1] = 16;
    sx7_put(cells, PROC_A + 4, 4, 1);
    sx7_put(cells, PROC_A + 8, 4, (5681u << 16) | 2199u);
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0x900);
    sx7_put(cells, PANEL_TIMING, 4, (1400u << 16) | 2207u);
    sx7_put(cells, PANEL_RASTER + 0x14, 4, 1u << 16);
    assert(sx7a_edge(rx, 0) && panel_frame(&m, 0));

    sx7_put(cells, PROC_A + 8, 4, (9181u << 16) | 2199u);
    assert(m.processor.next == 41668000);
    assert(panel_frame(&m, 41668000) & PROC_EDGE);
    assert(m.processor.last == 41668000 && m.processor.next == 41668000 + 67334667);
    sx7_put(cells, PROC_A + 8, 4, (5681u << 16) | 2199u);
    unsigned frames = 0;
    while (m.panel.next < m.processor.next) {
        assert(panel_frame(&m, m.panel.next) == PANEL_EDGE);
        assert(m.panel.period == 6186816000ULL && rates(14851, 48005));
        assert(sx7_get(cells, PROC_A + 0x70, 4) == 5681);
        ++frames;
    }
    assert(frames == 3);
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(m.processor.next - m.processor.last == 41668000);
    assert(sx7_get(cells, PROC_A + 0x70, 4) == 5681);
    assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == 4528);

    /* Anything beyond that is no raster of the firmware's. */
    const struct {
        unsigned reg, columns, low, high;
        uint8_t select;
    } limits[] = {
        {PROC_A + 8, 2200, 1080, 12600, 16},
        {PANEL_TIMING, 2208, 1080, 2900, 16},
        {PANEL_TIMING, 4400, 2160, 5800, 0},
    };
    for (unsigned i = 0; i < sizeof(limits) / sizeof(*limits); ++i) {
        uint64_t proc, panel;
        SX7Input in;
        uint32_t old = sx7_get(cells, limits[i].reg, 4);
        pll[1] = limits[i].select;
        for (unsigned j = 0; j < 4; ++j) {
            unsigned total = (const unsigned[]){limits[i].low, limits[i].high,
                                                limits[i].low - 1, limits[i].high + 1}[j];
            sx7_put(cells, limits[i].reg, 4, ((total - 1) << 16) | (limits[i].columns - 1));
            assert(sx7a_scan_program(&m, &in, &proc, &panel) == (j < 2));
        }
        sx7_put(cells, limits[i].reg, 4, old);
        pll[1] = 16;
    }
}

/* The tested progressive PC, SD and 720p paths feed the same clocks as
 * 1080p. VIC 1 at 25.175 MHz falls just short of 2275 upstream lines,
 * while VIC 2 at 27 MHz reaches that count. Both round to 59.94 Hz.
 * 100 and 120 Hz double the panel's pixel clock, and 2160p has a raster
 * of its own. A raster with the clock of the other one is not a mode. */
static void check_progressive_rates(void)
{
    static const struct {
        uint32_t word, rows, lines, input_count, panel_count, output;
    } inputs[] = {
        {0x8001, 2275, 1122, 2274, 1122, 0}, {0x8101, 2273, 1121, 2272, 1121, 0},
        {0x8089, 2261, 1115, 2260, 1115, 0}, {0x8090, 2273, 1121, 2272, 1121, 0},
        {0x8002, 2275, 1122, 2275, 1122, 0}, {0x8102, 2273, 1121, 2272, 1121, 0},
        {0x8003, 2275, 1122, 2275, 1122, 0}, {0x8103, 2273, 1121, 2272, 1121, 0},
        {0x8011, 2727, 1345, 2727, 1344, 0}, {0x8012, 2727, 1345, 2727, 1344, 0},
        {0x8004, 2273, 1121, 2272, 1121, 0}, {0x8104, 2275, 1122, 2275, 1122, 0},
        {0x8013, 2727, 1345, 2727, 1344, 0},
        {0x803f, 1136, 1121, 1136, 1120, 1}, {0x813f, 1137, 1122, 1137, 1121, 1},
        {0x8040, 1364, 1345, 1363, 1345, 1}, {0x80f0, 1364, 1345, 1363, 1345, 1},
        {0x80f1, 1136, 1121, 1136, 1120, 1},
        {0x8061, 2273, 2250, 2272, 2250, 2}, {0x8161, 2275, 2252, 2275, 2252, 2},
        {0x8060, 2727, 2700, 2727, 2699, 2}, {0x8066, 2273, 2250, 2272, 2250, 2},
    };
    static const struct {
        unsigned columns, select, units;
    } outputs[] = {{2208, 16, 2000}, {2208, 8, 1000}, {4400, 0, 500}};
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    active = 1;
    pll[0] = 98;
    sx7_put(video, SX7A_FRC_SOURCE, 4, 5);
    sx7_put(cells, PROC_A + 4, 4, 1);
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        SX7Media m = { .registers = cells, .video = video };
        m.capture.rx.stable = inputs[i].word;
        assert(sx7a_edge(&m.capture.rx, 0));
        unsigned rows = inputs[i].rows, lines = inputs[i].lines, output = inputs[i].output;
        unsigned columns = outputs[output].columns, units = outputs[output].units;
        sx7_put(cells, PROC_A + 8, 4, ((rows - 1) << 16) | 2199);
        sx7_put(cells, PANEL_TIMING, 4, ((lines - 1) << 16) | (columns - 1));
        for (unsigned select = 0; select < 32; select += 8) {
            uint64_t proc, panel;
            SX7Input in;
            bool paired = output == 2 ? select == 0 : select != 0;
            pll[1] = select;
            assert(sx7a_scan_program(&m, &in, &proc, &panel) == paired);
        }
        pll[1] = outputs[output].select;
        assert(panel_frame(&m, 0) == (PANEL_EDGE | PROC_EDGE));
        assert(sx7_get(cells, PROC_A + 0x70, 4) == inputs[i].input_count);
        assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == inputs[i].panel_count);
        assert(m.processor.next == (rows * 2200LL * 10 + 2) / 3);
        assert(m.panel.next == ((int64_t)lines * columns * units + 296) / 297);
        assert(published() == (uint64_t)lines * columns * units);
    }
}

/* The firmware sets up decoded film like film over HDMI, with two panel
 * frames for each picture. The processor starts on a field, and both line
 * counts describe the decoder's raster, whatever a cable carries. */
static void check_decoder_film(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    memset(scanout, 0, sizeof(scanout));
    SX7Media m = { .registers = cells, .video = video };
    SX7Input in;
    uint64_t proc, panel;
    active = 1;
    pll[0] = 98;
    pll[1] = 16;
    raster(MPD_COLUMNS, 2750); /* 24 Hz */
    raster(MPD_ROWS, 1125);
    raster(MPD_FAMILY, 1);
    raster(MPD_SHIFT, 1);
    raster(MPD_START, MPD_RUN);
    sx7_put(cells, SX7A_CAP_ROUTE, 4, 0x12110012);
    sx7_put(cells, SX7A_CAP_ENABLE, 4, 0x18380);
    sx7_put(cells, PROC_A + 4, 4, 1);
    sx7_put(cells, PROC_A + 8, 4, (5681u << 16) | 2199u);
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0x900);
    sx7_put(cells, PANEL_TIMING, 4, (1400u << 16) | 2207u);
    sx7_put(cells, PANEL_RASTER + 0x14, 4, 1u << 16);
    /* A 60 Hz computer stays locked behind the film. */
    SX7Receiver *rx = &m.capture.rx;
    *rx = (SX7Receiver){ .stable = 0x8010, .next = 100 };
    assert(sx7a_edge(rx, 100));

    /* The panel takes its rate at once. The first picture is still due. */
    sx7a_feed_post(&m, 2000);
    assert(panel_frame(&m, 2000) == PANEL_EDGE);
    assert(m.feed.next == 41668666 && m.processor.next == m.feed.next);
    assert(m.panel.period == 6186816000ULL && published() == m.panel.period);
    assert(!sx7_get(cells, PROC_A + 0x70, 4));
    assert(sx7a_feed_post(&m, m.feed.next));
    assert(panel_frame(&m, m.feed.last) == (PANEL_EDGE | PROC_EDGE));
    assert(sx7_get(cells, PROC_A + 0x64, 4) == sx7a_video_stamp(41668666));
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(41668666));
    assert(sx7_get(cells, PROC_A + 0x70, 4) == 5681);
    assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == 2802);
    assert(rates(23999, 48005));
    assert(m.processor.next == 41668666 + 41668000);

    /* 2178 x 1129 pixels at 148.5 MHz last exactly 2,258 processor lines.
     * Counting from the field time in whole ns would lose the last one. */
    raster(MPD_COLUMNS, 2178);
    raster(MPD_ROWS, 1129);
    raster(MPD_SHIFT, 0);
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(sx7_get(cells, PROC_A + 0x70, 4) == 2258);

    /* The 2160p output on the Home screen has half as long lines. Neither
     * raster runs from the other's pixel clock. */
    sx7_put(cells, PANEL_TIMING, 4, (2811u << 16) | 4399u);
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    pll[1] = 0;
    assert(sx7a_scan_program(&m, &in, &proc, &panel) && panel == 6186400000ULL);
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == 5625);
    assert(rates(23999, 48009) && published() == panel);
    pll[1] = 16;
    sx7_put(cells, PANEL_TIMING, 4, (1400u << 16) | 2207u);

    /* Interlaced video, the HDMI 5 converter, a stopped decoder. */
    assert(sx7a_scan_program(&m, &in, &proc, &panel));
    raster(MPD_INTERLACED, 1);
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    assert(panel_frame(&m, m.panel.next) == PANEL_EDGE);
    assert(!m.processor.period && published() == SX7A_SCAN_60);
    assert(!sx7_get(cells, PROC_A + 0x70, 4) && !sx7_get(cells, PANEL_RASTER + 0x70, 4));
    raster(MPD_INTERLACED, 0);
    sx7_put(video, SX7A_FRC_SOURCE, 4, 6);
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));
    sx7_put(video, SX7A_FRC_SOURCE, 4, 5);
    assert(sx7a_scan_program(&m, &in, &proc, &panel) && in.hz == 148500000);
    raster(MPD_START, 0);
    assert(!sx7a_scan_program(&m, &in, &proc, &panel));

    /* Without its fields the locked computer is the input again. */
    sx7a_feed_post(&m, m.feed.next);
    assert(!m.feed.next && sx7a_scan_program(&m, &in, &proc, &panel));
    assert(in.last == rx->last && in.next == rx->next && in.pixels == 2200 * 1125);

    /* A decoder that starts before the panel's first frame has no field
     * in the past to start from. */
    raster(MPD_START, MPD_RUN);
    SX7Media fresh = { .registers = cells, .video = video };
    sx7a_feed_post(&fresh, 0);
    assert(panel_frame(&fresh, 0) == PANEL_EDGE);
    assert(fresh.processor.next == 16558666 && fresh.feed.next == 16558666);
}

int main(void)
{
    check_wakeups();
    check_console();
    check_timing_events();
    check_panel_deadlines();
    check_video_stamps();
    check_independent_edges();
    check_phase_step();
    check_progressive_rates();
    check_decoder_film();
    return 0;
}
