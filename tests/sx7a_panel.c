/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check the frames of the M60-D1's display processor and panel.
 *
 * Covers their interrupts and time stamps, the clocks of the two rasters that
 * the stock firmware programs, and the line counts that it steers by with
 * progressive HDMI and decoded video. sx7a_follow.c checks the rates that
 * result, also for interlaced, faster and missing inputs. Another check changes
 * the bank of scaler registers (lumo-banks.h). The ARM's mixer and
 * its IRQ 116 only take the panel's period from here (sx7a_vsync.c). How a
 * picture arrives is in sx7a_capture.c. */
#include "sx7a_display.h"
#include <stdio.h>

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

/* Input 30 of the interrupt controller, or 32 for the right half's unit. The three timing events that the
 * display firmware enables arrive with the panel's frame, but only while both
 * halves of their timing word are set. */
static void check_timing_events(uint32_t unit)
{
    const uint64_t line = 1ULL << (unit ? 32 : 30);
    active = 0;
    SX7Media m = { .registers = cells, .video = video };
    assert(!panel_ack_register(DETN_STATUS + unit) && !panel_ack_register(DETN_TIMING + unit));
    control(&m, DETN_CONTROL + unit, 0x10015);
    sx7_put(cells, DETN_TIMING + unit, 4, 0x0112c896);
    panel_tick(&m, 0);
    assert(panel_pending(&m) == 0);
    active = 1;
    sx7_put(cells, DETN_TIMING + unit, 4, 0x01120000);
    panel_tick(&m, 16666667);
    assert(panel_pending(&m) == PANEL_LINE);
    sx7_put(cells, DETN_TIMING + unit, 4, 0x0112c896);
    panel_tick(&m, 33333333);
    assert(panel_pending(&m) == PANEL_LINE);
    /* An unrelated status byte must survive capture and clear. */
    sx7_put(cells, DETN_STATUS + unit, 4, 0xf0a50100);
    panel_tick(&m, 33533334);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == 13333333);
    assert(sx7_get(cells, 0x19a00864, 4) == 13333333);
    assert(m.panel.next == 50000000);
    assert(panel_pending(&m) == (line | PANEL_LINE));
    assert(sx7_get(cells, DETN_STATUS + unit, 4) == 0xf0a50115);
    control(&m, DETN_CONTROL + unit, 0x10015 | (1u << 17));
    assert(sx7_get(cells, DETN_STATUS + unit, 1) == 0x14);
    control(&m, DETN_CONTROL + unit, 0x10001);
    assert(panel_pending(&m) == PANEL_LINE);
    panel_tick(&m, 50000000);
    assert(panel_pending(&m) == (line | PANEL_LINE));
    control(&m, DETN_CONTROL + unit, 0x10015 | (0x15u << 17));
    assert(panel_pending(&m) == PANEL_LINE);
    assert(sx7_get(cells, DETN_STATUS + unit, 4) == 0xf0a50100);
    control(&m, DETN_CONTROL + unit, 0x15);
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
        PROC_A + 8, PROC_A + 0x70, 0x19a00870,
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

static void set_totals(unsigned rows, unsigned lines, unsigned columns)
{
    sx7_put(cells, PROC_A + 8, 4, ((rows - 1) << 16) | 2199u);
    sx7_put(cells, PANEL_TIMING, 4, ((lines - 1) << 16) | (columns - 1));
}

/* Whole lines of each raster in one period of what feeds it. */
static bool counted(unsigned input, unsigned processor)
{
    return sx7_get(cells, PROC_A + 0x70, 4) == input &&
           sx7_get(cells, PANEL_RASTER + 0x70, 4) == processor;
}

/* A 24 Hz input, with totals like those of profile 488. Processor A runs
 * 2200 x 5852 at 309 MHz and the panel two frames of 2208 x 1401 at
 * 148.5 MHz in that time. */
static void check_independent_edges(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media m = { .registers = cells, .video = video };
    const uint64_t processor = 1ULL << 27;
    SX7Receiver *rx = &m.capture.rx;
    rx->stable = 0x8020;
    active = 1;
    pll[0] = 98;
    pll[1] = 16;
    set_totals(5852, 1401, 2208);
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0x900);
    uint64_t proc, panel;
    assert(!sx7a_scan_program(&m, &proc, &panel)); /* processor A is off */
    sx7_put(cells, PROC_A + 4, 4, 1);
    assert(sx7a_scan_program(&m, &proc, &panel));
    assert(proc == UINT64_C(1274565600000) && panel == UINT64_C(637242048000));
    assert(sx7a_edge(rx, 0));
    assert(!published() && panel_frame(&m, 0) == (PANEL_EDGE | PROC_EDGE));
    assert(rates(24001, 48005) && published() == panel);
    assert(counted(5852, 2802));
    assert(panel_pending(&m) == (processor | PANEL_LINE));
    control(&m, PROC_A + PROC_CLEAR, 9);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(!panel_pending(&m));
    assert(m.panel.next == 20831031 && m.processor.next == 41664725);

    /* Twice as many panel frames. The intervening interrupt must leave
     * both the processor output and panel input stamps alone. */
    assert(!sx7a_panel_access(&m, 20831030));
    assert(sx7a_panel_access(&m, 20831031));
    assert(panel_pending(&m) == PANEL_LINE);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(sx7a_panel_access(&m, 41664725 - 1));
    assert(panel_pending(&m) == PANEL_LINE);
    assert(!sx7_get(cells, PROC_A + 0x68, 4) && !sx7_get(cells, PANEL_RASTER + 0x64, 4));
    uint32_t output = sx7a_video_stamp(41662061);
    assert(sx7_get(cells, PANEL_RASTER + 0x68, 4) == output);
    assert(sx7_get(cells, PANEL_RASTER + 0x6c, 4) == output);
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(sx7a_panel_access(&m, 41664725));
    assert(panel_pending(&m) == processor);
    uint32_t stamp = sx7a_video_stamp(41664725);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == stamp);
    assert(sx7_get(cells, PROC_A + 0x6c, 4) == stamp);
    assert(sx7_get(cells, PANEL_RASTER + 0x64, 4) == stamp);
    assert(sx7_get(cells, PANEL_RASTER + 0x68, 4) == output);
    assert(sx7_get(video, PANEL_FRAMES, 4) == 3 && sx7_get(video, PANEL_MMIO, 4) == 2);
    control(&m, PROC_A + PROC_CLEAR, 9);

    /* A changed panel period applies after the current deadline. Neither
     * this write nor a masked processor event moves the other clock. */
    int64_t due = m.panel.next;
    set_totals(5852, 1402, 2208);
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0);
    assert(!panel_frame(&m, due - 1) && panel_frame(&m, due) == PANEL_EDGE);
    assert(m.panel.next == 83338990 && m.processor.next == 83329450);
    assert(published() == panel + 2208 * sx7a_pixel_units(2));
    control(&m, PANEL_CONTROL, 1u << 24);
    assert(panel_frame(&m, m.processor.next) == PROC_EDGE);
    assert(!panel_pending(&m) && sx7_get(video, PANEL_FRAMES, 4) == 4);
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(83329450));

    /* Without a raster for processor A the two share one 60 Hz clock. It
     * keeps the panel's phase, and there is nothing to count. */
    sx7_put(cells, PROC_A + 4, 4, 0);
    due = m.panel.next;
    assert(panel_frame(&m, due) == PANEL_EDGE);
    assert(!m.processor.period && m.panel.period == SX7A_SCAN_60);
    assert(rates(0, 60000) && published() == SX7A_SCAN_60 && counted(0, 0));
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(due));
    assert(!panel_frame(&m, due + 16000000));

    /* With one they part again, at a frame that they still share. */
    sx7_put(cells, PROC_A + 4, 4, 1);
    due = m.panel.next;
    assert(panel_frame(&m, due) == (PANEL_EDGE | PROC_EDGE));
    assert(m.processor.last == due && m.panel.last == due);
    assert(m.processor.next == due + 41664725 && m.panel.next == due + 20845899);
    assert(rates(24001, 47971) && counted(5852, 2802));

    /* The processor switches from the long film period to 2,341 lines. A
     * late poll passes two frames of the new length. The panel's count must
     * describe the latest one. */
    set_totals(2341, 1402, 2208);
    due = m.processor.next;
    int64_t late = due + 40000000;
    assert(panel_frame(&m, late) == (PANEL_EDGE | PROC_EDGE));
    assert(m.processor.last == due + 33334628);
    assert(sx7_get(cells, PANEL_RASTER + 0x70, 4) == 1120);
    assert(!panel_frame(&m, late));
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
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0x900);
    set_totals(5852, 1401, 2208);
    assert(sx7a_edge(rx, 0) && panel_frame(&m, 0));

    set_totals(9182, 1401, 2208);
    assert(m.processor.next == 41664725);
    assert(panel_frame(&m, 41664725) & PROC_EDGE);
    assert(m.processor.last == 41664725 && m.processor.next == 41664725 + 65373463);
    set_totals(5852, 1401, 2208);
    unsigned frames = 0;
    while (m.panel.next < m.processor.next) {
        assert(panel_frame(&m, m.panel.next) == PANEL_EDGE);
        assert(m.panel.period == UINT64_C(637242048000) && rates(15297, 48005));
        assert(sx7_get(cells, PROC_A + 0x70, 4) == 5852);
        ++frames;
    }
    assert(frames == 3);
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(m.processor.next - m.processor.last == 41664725);
    assert(counted(5852, 4396));

    /* Anything beyond that is no raster of the firmware's. Without one of
     * its own the panel runs at 60 Hz, and processor A goes on. */
    uint64_t proc, panel;
    static const unsigned rows[] = {1080, 12600, 1079, 12601};
    for (unsigned i = 0; i < 4; ++i) {
        set_totals(rows[i], 1401, 2208);
        assert(sx7a_scan_program(&m, &proc, &panel) == (i < 2));
    }
    set_totals(5852, 1401, 2208);
    sx7_put(cells, PROC_A + 8, 4, (5851u << 16) | 2207u);
    assert(!sx7a_scan_program(&m, &proc, &panel));
    static const struct {
        unsigned lines, columns, select;
        bool valid;
    } limits[] = {
        {1080, 2208, 16, true}, {2900, 2208, 16, true}, {1079, 2208, 16, false}, {2901, 2208, 16, false},
        {2160, 4400, 0, true}, {5800, 4400, 0, true}, {2159, 4400, 0, false}, {5801, 4400, 0, false},
        {1401, 2200, 16, false}, {1401, 4400, 16, false}, {2802, 2208, 0, false},
    };
    for (unsigned i = 0; i < sizeof(limits) / sizeof(*limits); ++i) {
        set_totals(5852, limits[i].lines, limits[i].columns);
        pll[1] = limits[i].select;
        assert(sx7a_scan_program(&m, &proc, &panel) && proc == UINT64_C(1274565600000));
        assert((panel != SX7A_SCAN_60) == limits[i].valid);
    }
}

/* The tested progressive PC, SD, 1080p and 720p paths feed the same clocks.
 * 100 and 120 Hz double the panel's pixel clock, and 2160p has a raster of
 * its own. A raster with the clock of the other one is not a mode. */
static void check_progressive_rates(void)
{
    static const struct {
        uint32_t word, rows, lines, input_count, panel_count, output;
    } inputs[] = {
        {0x8001, 2344, 1122, 2343, 1122, 0}, {0x8101, 2341, 1121, 2340, 1120, 0},
        {0x8089, 2329, 1115, 2328, 1115, 0}, {0x8090, 2341, 1121, 2340, 1120, 0},
        {0x8002, 2344, 1122, 2343, 1122, 0}, {0x8102, 2341, 1121, 2340, 1120, 0},
        {0x8003, 2344, 1122, 2343, 1122, 0}, {0x8103, 2341, 1121, 2340, 1120, 0},
        {0x8011, 2809, 1345, 2809, 1345, 0}, {0x8012, 2809, 1345, 2809, 1345, 0},
        {0x8004, 2341, 1121, 2340, 1120, 0}, {0x8104, 2344, 1122, 2343, 1122, 0},
        {0x8010, 2341, 1121, 2340, 1120, 0}, {0x8110, 2344, 1122, 2343, 1122, 0},
        {0x801f, 2809, 1345, 2809, 1345, 0}, {0x8013, 2809, 1345, 2809, 1345, 0},
        {0x803f, 1171, 1121, 1170, 1121, 1}, {0x813f, 1172, 1122, 1171, 1122, 1},
        {0x8040, 1405, 1345, 1404, 1345, 1}, {0x80f0, 1405, 1345, 1404, 1345, 1},
        {0x80f1, 1171, 1121, 1170, 1121, 1},
        {0x8061, 2341, 2250, 2340, 2250, 2}, {0x8161, 2344, 2252, 2343, 2252, 2},
        {0x8060, 2809, 2700, 2809, 2699, 2}, {0x8066, 2341, 2250, 2340, 2250, 2},
    };
    /* The clocks in units of 500 kHz, so that they are whole numbers. */
    static const struct {
        unsigned columns, select, clock;
    } outputs[] = {{2208, 16, 297}, {2208, 8, 594}, {4400, 0, 1188}};
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    active = 1;
    pll[0] = 98;
    sx7_put(cells, PROC_A + 4, 4, 1);
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        SX7Media m = { .registers = cells, .video = video };
        m.capture.rx.stable = inputs[i].word;
        assert(sx7a_edge(&m.capture.rx, 0));
        unsigned rows = inputs[i].rows, output = inputs[i].output;
        unsigned columns = outputs[output].columns, clock = outputs[output].clock;
        int64_t pixels = (int64_t)inputs[i].lines * columns;
        set_totals(rows, inputs[i].lines, columns);
        for (unsigned select = 0; select < 32; select += 8) {
            pll[1] = select;
            assert((sx7a_panel_line(m.registers) != 0) == (output == 2 ? select == 0 : select != 0));
        }
        pll[1] = outputs[output].select;
        assert(panel_frame(&m, 0) == (PANEL_EDGE | PROC_EDGE));
        assert(counted(inputs[i].input_count, inputs[i].panel_count));
        assert(m.processor.next == (rows * 2200LL * 1000 + 308) / 309);
        assert(m.panel.next == (pixels * 2000 + clock - 1) / clock);
        assert(published() == (uint64_t)pixels * sx7a_pixel_units(outputs[output].select >> 3));
    }
}

/* The firmware sets up decoded film like film over HDMI, with two panel
 * frames for each picture. Both line counts describe the decoder's raster,
 * whatever a cable carries. */
static void check_decoder_film(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    memset(scanout, 0, sizeof(scanout));
    SX7Media m = { .registers = cells, .video = video };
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
    sx7_put(cells, PROC_A + PROC_ENABLE, 4, 0x900);
    set_totals(5852, 1401, 2208);
    /* A 60 Hz computer stays locked behind the film. */
    SX7Receiver *rx = &m.capture.rx;
    *rx = (SX7Receiver){ .stable = 0x8010, .next = 100 };
    assert(sx7a_edge(rx, 100));

    /* The picture's time stamp does not move processor A's frames. */
    sx7a_feed_post(&m, 2000);
    assert(panel_frame(&m, 2000) == (PANEL_EDGE | PROC_EDGE));
    assert(rates(24001, 48005) && counted(5852, 2802));
    assert(m.feed.next == 41668666 && m.processor.next == 41664725);
    assert(panel_frame(&m, 41664725) & PROC_EDGE);
    assert(sx7a_feed_post(&m, m.feed.next));
    assert(sx7_get(cells, PROC_A + 0x64, 4) == sx7a_video_stamp(41668666));
    assert(sx7_get(cells, PROC_A + 0x68, 4) == sx7a_video_stamp(41664725));

    /* 2178 x 1100 pixels at 148.5 MHz last exactly 2,266 processor lines.
     * Counting from the field time in whole ns would lose the last one. */
    raster(MPD_COLUMNS, 2178);
    raster(MPD_ROWS, 1100);
    raster(MPD_SHIFT, 0);
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(counted(2266, 2802));

    /* The 2160p output on the Home screen has half as long lines. Until its
     * clock is selected the panel has no raster to count with. */
    set_totals(5852, 2812, 4400);
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(counted(2266, 0) && published() == SX7A_SCAN_60);
    pll[1] = 0;
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(counted(2266, 5624) && rates(24001, 48009));
    assert(published() == UINT64_C(637199200000));

    /* A stopped decoder has nothing to count. Without its fields the locked
     * computer is the input again. */
    raster(MPD_START, 0);
    assert(panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(counted(0, 5624));
    sx7a_feed_post(&m, m.feed.next);
    assert(!m.feed.next && panel_frame(&m, m.processor.next) & PROC_EDGE);
    assert(counted(2340, 5624) && rates(24001, 48009));
}

/* The firmware's request for the other bank of scaler registers. */
static void bank_request(SX7Media *s, uint32_t base, uint32_t value)
{
    sx7_put(s->registers, base + 0x7f0, 4, value);
    banks_write(&s->banks[0], s->registers, PROC_A, base + 0x7f0);
    banks_write(&s->banks[1], s->registers, PROC_B, base + 0x7f0);
}

static void check_banks(void)
{
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    SX7Media s = {.registers = cells, .video = video};
    active = 1;
    for (unsigned side = 0; side < 2; side++) {
        uint32_t base = side ? PROC_B : PROC_A, status = base + 0x2ff8;
        sx7_put(cells, status, 4, 9);
        proc_tick(&s, base);
        assert(sx7_get(cells, status, 4) == 9);
        assert(sx7_get(video, PANEL_BANK, 4) == (side ? 2 : 1)); /* always that of processor A */
        /* Clear, then set. The change waits for the frame and withdraws the request. */
        bank_request(&s, base, 0xe6ffa060);
        bank_request(&s, base, 0xe6ffe060);
        assert(sx7_get(cells, status, 4) == 9);
        proc_tick(&s, base);
        assert(sx7_get(cells, status, 4) == 0x80000009 && sx7_get(cells, base + 0x7f0, 4) == 0xe6ffa060);
        assert(sx7_get(video, PANEL_BANK, 4) == 2);
        /* Clearing it again, as the firmware does eight frames later, asks for nothing. */
        bank_request(&s, base, 0xe6ffa060);
        proc_tick(&s, base);
        assert(sx7_get(cells, status, 4) == 0x80000009);
        /* Two requests before one frame are one change. Side A goes back, so side B is seen alone. */
        if (!side) {
            bank_request(&s, base, 0xe6ffe060);
            bank_request(&s, base, 0xe6ffe060);
            proc_tick(&s, base);
            assert(sx7_get(cells, status, 4) == 9 && sx7_get(video, PANEL_BANK, 4) == 1);
            bank_request(&s, base, 0xe6ffe060);
            proc_tick(&s, base);
        }
    }
    memset(cells, 0, sizeof(cells));
    memset(video, 0, sizeof(video));
    active = 0;
    puts("PASS  Banks of scaler registers");
}

int main(void)
{
    check_banks();
    check_wakeups();
    check_console();
    check_timing_events(0);
    check_timing_events(DETN_UNIT_B);
    check_panel_deadlines();
    check_video_stamps();
    check_independent_edges();
    check_phase_step();
    check_progressive_rates();
    check_decoder_film();
    return 0;
}
