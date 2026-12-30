/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Drive the SX7A converter endpoint through the I2C registers in the order
 * the stock kernel driver uses: a START with up to 32 FIFO bytes, NEXT for
 * each further FIFO, a repeated START to read and a final STOP. Frames are
 * built the way the stock display library builds them. A virtual clock
 * stands in for QEMU's. No firmware, panel or host bus is involved. */
#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#define LUMO_SX7B_DRAW 1
#define LUMO_SX7A_488 1
#define QEMU_CLOCK_VIRTUAL 0
#include "../hardware/lumo-amp.h"

static uint32_t sx7_get(uint8_t *bus, uint32_t address, unsigned size);
static void sx7_put(uint8_t *bus, uint32_t address, unsigned size, uint32_t value);
#include "../hardware/lumo-frcx.h"
#include "../hardware/lumo-frcx-reset.h"
#include "../hardware/lumo-light.h"
#include "../hardware/lumo-retimer.h"

typedef struct {
    SX7Amp amp;
    SX7Frcx frcx;
    SX7Light light;
    SX7Retimer retimer;
    uint8_t registers[0x4000];
    /* The real shared page is aligned for structured EDID reports. */
    _Alignas(SX7DdcReport) uint8_t video[0x8000];
    int64_t i2c_due[4];
    unsigned irq[160];
} SX7;
static SX7 board;
static int64_t now = 1;
static bool lines[160];
static uint32_t capture_route; /* the display processor's capture block */
static uint32_t panel_total, panel_family, panel_select, panel_color; /* its panel raster */

static int64_t qemu_clock_get_ns(int kind)
{
    assert(kind == QEMU_CLOCK_VIRTUAL);
    return now;
}

static void qemu_set_irq(unsigned index, bool asserted)
{
    assert(index < 160);
    lines[index] = asserted;
}

/* No host here sets the converter's event mask (tests/sx7a_gpio.c does). */
static void gpio_pulse(SX7 *s, unsigned pin)
{
    (void)s;
    (void)pin;
    assert(!"Unexpected event pulse");
}

#include "../hardware/lumo-i2c.h"
_Static_assert(SX7A_FRC_CAPS + sizeof(SX7DdcReport) == SX7A_RX_STEREO(0), "HDMI 5 EDID boundary");
_Static_assert(LIGHT_DETACHED + 4 <= TAS_CONTROL && TAS_CONTROL + 4 <= TAS_CONFIG &&
               TAS_CONFIG + 4 <= 0x6600 && 0x6600 <= I2C_MISSING, "TAS report boundary");
_Static_assert(SX7A_HARNESS_END <= I2C_MISSING && I2C_MISSING_END == sizeof(board.video),
               "I2C counter page overlaps the connector observations or exceeds video");

static uint8_t *checked(uint8_t *bus, uint32_t address, unsigned size)
{
    if (bus == board.video) {
        assert((address >= FRCX_COUNT || (size == 4 && address >= 20 && address <= 60))
               && address + size <= sizeof(board.video) && !(address % size));
        return bus + address;
    }
    assert(bus == board.registers);
    if (address == SX7A_CAP_ROUTE && size == 4) {
        return (uint8_t *)&capture_route;
    }
    if (address == PANEL_COLOR) {
        return (uint8_t *)&panel_color;
    }
    if (address == PANEL_TIMING || address == PANEL_PLL_FAMILY || address == PANEL_PLL_SELECT) {
        return (uint8_t *)(address == PANEL_TIMING ? &panel_total : address == PANEL_PLL_FAMILY ? &panel_family : &panel_select);
    }
    assert(size == 1 && address - I2C_BASE < sizeof(board.registers));
    return bus + (address - I2C_BASE);
}

static uint32_t sx7_get(uint8_t *bus, uint32_t address, unsigned size)
{
    uint8_t *p = checked(bus, address, size);
    uint32_t v = 0;
    for (unsigned i = 0; i < size; ++i) {
        v |= (uint32_t)p[i] << (8 * i);
    }
    return v;
}

static void sx7_put(uint8_t *bus, uint32_t address, unsigned size, uint32_t value)
{
    uint8_t *p = checked(bus, address, size);
    for (unsigned i = 0; i < size; ++i) {
        p[i] = value >> (8 * i);
    }
}

#define PORT (I2C_BASE + (FRCX_PORT << 12))
#define IRQ (83 - 32)
#define WRITE (FRCX_ADDRESS << 1)
#define READ (WRITE | 1)

static void post(uint32_t off, uint8_t value)
{
    uint32_t word = i2c_write(&board, PORT + off, value);
    sx7_put(board.registers, PORT + off, 1, word);
}

static void run(uint8_t command, uint8_t expected)
{
    post(0, I2C_ENABLE | command);
    assert(sx7_get(board.registers, PORT, 1) == I2C_ENABLE);
    now = board.i2c_due[FRCX_PORT];
    assert(now && !lines[IRQ]);
    i2c_tick(&board, now - 1);
    assert(!lines[IRQ]);
    i2c_tick(&board, now);
    assert(lines[IRQ] && sx7_get(board.registers, PORT + 12, 1) == expected);
    post(12, 15);
    assert(!lines[IRQ] && !board.i2c_due[FRCX_PORT]);
}

/* The driver's write: the sub-address leads the first FIFO. */
static void write_sub(uint8_t sub, const uint8_t *data, unsigned size)
{
    unsigned sent = 0, room = FRCX_FIFO - 1;
    post(4, WRITE);
    post(8, sub);
    for (uint8_t command = FRCX_START;; command = FRCX_NEXT, room = FRCX_FIFO) {
        for (; room && sent < size; room--) {
            post(8, data[sent++]);
        }
        run(command, I2C_DONE);
        if (sent == size) {
            break;
        }
    }
    run(FRCX_STOP, I2C_ENDED);
}

/* The driver's read: select the sub-address, then a repeated START. */
static void read_sub(uint8_t sub, uint8_t *data, unsigned size)
{
    unsigned got = 0;
    post(4, WRITE);
    post(8, sub);
    run(FRCX_START, I2C_DONE);
    for (uint8_t command = FRCX_START;; command = FRCX_NEXT) {
        unsigned part = size - got < FRCX_FIFO ? size - got : FRCX_FIFO;
        post(44, part);
        if (command == FRCX_START) {
            post(4, READ);
        }
        run(command, I2C_DONE);
        assert(frcx_reading(&board.frcx));
        while (part--) {
            data[got++] = frcx_pop(&board.frcx);
        }
        if (got == size) {
            break;
        }
    }
    assert(frcx_pop(&board.frcx) == 0xff);
    run(FRCX_STOP, I2C_ENDED);
}

static uint8_t sequence;
static uint8_t frame[FRCX_FRAME];

static unsigned build(unsigned command, const uint8_t *parameters, unsigned size)
{
    frame[0] = FRCX_HEAD;
    frame[1] = ++sequence;
    frame[2] = command;
    frame[3] = command >> 8;
    if (size) {
        memcpy(frame + 6, parameters, size);
    }
    if (!(command >> 8)) {
        frame[4] = size;
        frame[5] = size >> 8;
        return size + 6;
    }
    frame[4] = size + 1;
    frame[5] = (size + 1) >> 8;
    uint8_t sum = 0;
    for (unsigned i = 1; i < size + 6; i++) {
        sum += frame[i];
    }
    frame[size + 6] = sum;
    return size + 7;
}

static uint8_t status(void)
{
    uint8_t value;
    read_sub(FRCX_SUB_STATUS, &value, 1);
    return value;
}

/* Send one command and return the reply size after the host's own checks. */
static unsigned ask(unsigned command, const uint8_t *parameters, unsigned size, uint8_t *reply)
{
    uint8_t head[4];
    write_sub(FRCX_SUB_COMMAND, frame, build(command, parameters, size));
    assert(status() == FRCX_READY && !status());
    if (command != FRCX_PARAMETERS && !frcx_reply_size(command)) {
        return 0; /* no reply at all */
    }
    read_sub(FRCX_SUB_REPLY, head, 1);
    read_sub(FRCX_SUB_REPLY, head + 1, 1);
    read_sub(FRCX_SUB_REPLY, head + 2, 2);
    assert(head[0] == FRCX_HEAD && head[1] == sequence);
    unsigned bytes = head[2] | head[3] << 8;
    assert(bytes <= FRCX_REPLY);
    if (bytes) {
        read_sub(FRCX_SUB_REPLY, reply, bytes);
    }
    return bytes;
}

static uint32_t counter(unsigned index)
{
    return sx7_get(board.video, FRCX_COUNT + 4 * index, 4);
}

static void record(unsigned slot, unsigned command, unsigned argument, unsigned size, uint32_t count)
{
    uint32_t base = FRCX_COUNT + 32 + FRCX_RECORD * slot;
    assert(sx7_get(board.video, base, 2) == command && sx7_get(board.video, base + 2, 2) == argument);
    assert(sx7_get(board.video, base + 4, 2) == size && sx7_get(board.video, base + 8, 4) == count);
}

static void select_amp(uint8_t sub)
{
    post(4, 0x36);
    post(8, sub);
}

static uint8_t read_amp(uint8_t sub)
{
    select_amp(sub);
    run(AMP_START, I2C_DONE);
    post(4, 0x37);
    post(44, 1);
    run(AMP_START, I2C_DONE);
    uint8_t b = amp_pop(&board.amp);
    assert(amp_pop(&board.amp) == 0xff);
    run(AMP_STOP, I2C_ENDED);
    return b;
}

static void test_amp(void)
{
    SX7Amp *a = &board.amp;
    uint32_t frames = board.frcx.frames;
    uint32_t rejected = board.frcx.rejected;
    assert(AMP_PORT == FRCX_PORT && AMP_ADDRESS == 0x1b && AMP_ADDRESS != FRCX_ADDRESS);
    /* The comparison board's amplifier is absent. */
    post(4, 0x3a);
    post(8, 0x01);
    run(AMP_START, I2C_DONE | I2C_NACK);
    assert(!a->initialized);
    assert(!sx7_get(board.video, TAS_CONTROL, 4));
    assert(!sx7_get(board.video, TAS_CONFIG, 4));
    assert(read_amp(1) == 0x70 && read_amp(7) == 0xff);
    assert(sx7_get(board.video, TAS_CONTROL, 4) == 0xb43030ff);
    assert(sx7_get(board.video, TAS_CONFIG, 4) == 0x80010005);
    select_amp(1);
    post(8, 0);
    run(AMP_START, I2C_DONE);
    run(AMP_STOP, I2C_ENDED);
    assert(read_amp(1) == 0x70);

    select_amp(0x1b);
    post(8, 0);
    run(AMP_START, I2C_DONE);
    run(AMP_STOP, I2C_ENDED);
    assert(read_amp(0x1b) == 0x80);
    assert(sx7_get(board.video, TAS_CONTROL, 4) == 0xbc3030ff);
    now += TAS_TRIM_NS;
    i2c_tick(&board, now); /* Complete without polling the trim register. */
    assert(sx7_get(board.video, TAS_CONTROL, 4) == 0xf43030ff);
    assert(read_amp(0x1b) == 0xc0 && sx7_get(board.video, 40, 4) == 1);

    select_amp(6);
    post(8, 3);
    post(8, 0x45);
    run(AMP_START, I2C_DONE);
    run(AMP_STOP, I2C_ENDED);
    assert(read_amp(6) == 3 && read_amp(7) == 0x45);
    assert(sx7_get(board.video, TAS_CONTROL, 4) == 0xf7303045);
    assert(sx7_get(board.video, 44, 4) == 1 && sx7_get(board.video, 48, 4) == 1);

    /* An ignored fine setting still completes the transfer. Also check
     * that a valid channel write before it is committed independently. */
    select_amp(0x0a);
    post(8, 0x82);
    run(AMP_START, I2C_DONE);
    run(AMP_STOP, I2C_ENDED);
    assert((read_amp(0x0a) & 3) == 2 && sx7_get(board.video, 48, 4) == 2);
    select_amp(9);
    post(8, 0x31);
    post(8, 0x03);
    run(AMP_START, I2C_DONE);
    run(AMP_STOP, I2C_ENDED);
    assert(read_amp(9) == 0x31 && (read_amp(0x0a) & 3) == 2);
    assert(sx7_get(board.video, 48, 4) == 3);
    assert(sx7_get(board.video, TAS_CONFIG, 4) == 0x80010205);

    /* Two full filter sections and a truncated one, spanning two FIFOs. */
    select_amp(0x29);
    for (unsigned i = 1; i <= 31; ++i) {
        post(8, i);
    }
    run(AMP_START, I2C_DONE);
    assert(a->tas.biquads == 1 && a->tas.offset == 11);
    for (unsigned i = 32; i <= 43; ++i) {
        post(8, i);
    }
    run(AMP_NEXT, I2C_DONE);
    run(AMP_STOP, I2C_ENDED);
    assert(sx7_get(board.video, 52, 4) == 2 && sx7_get(board.video, 56, 4) == 1);
    select_amp(0x29);
    run(AMP_START, I2C_DONE);
    post(4, 0x37);
    post(44, 32);
    run(AMP_START, I2C_DONE);
    for (unsigned i = 1; i <= 32; ++i) {
        assert(amp_pop(a) == i);
    }
    post(44, 10);
    run(AMP_NEXT, I2C_DONE);
    for (unsigned i = 33; i <= 40; ++i) {
        assert(amp_pop(a) == i);
    }
    assert(amp_pop(a) == 0 && amp_pop(a) == 0x80);
    run(AMP_STOP, I2C_ENDED);
    assert(!a->rejected && !a->active && sx7_get(board.video, 56, 4) == 1);

    /* Converter requests still reach the display, including after a NACK. */
    select_amp(0x51);
    post(8, 3);
    run(AMP_START, I2C_DONE | I2C_NACK);
    assert(a->rejected == 1 && sx7_get(board.video, 60, 4) == 1);
    assert(board.frcx.frames == frames && board.frcx.rejected == rejected);
    uint8_t reply[FRCX_REPLY];
    assert(ask(FRCX_BOOT_STATUS, NULL, 0, reply) == 1 && reply[0] == FRCX_BOOT_OVER);
    assert(read_amp(7) == 0x45 && !board.frcx.active);

    /* Standby, master volume, soft mute and channel levels are independent. */
    static const uint8_t cases[][6] = {
        {0, 0, 0x30, 0x30, 0x30, 0}, {0, 1, 0x30, 0x30, 0x30, 1},
        {0, 2, 0x30, 0x30, 0x30, 2}, {0, 3, 0x30, 0x30, 0x30, 3},
        {0, 0, 0x30, 0xff, 0x30, 1}, {0, 1, 0x30, 0x30, 0xff, 3},
        {0, 0, 0xff, 0x30, 0x30, 3}, {0x40, 0, 0x30, 0x30, 0x30, 3},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        select_amp(5);
        for (unsigned j = 0; j < 5; ++j) {
            post(8, cases[i][j]);
        }
        run(AMP_START, I2C_DONE);
        run(AMP_STOP, I2C_ENDED);
        assert(((sx7_get(board.video, TAS_CONTROL, 4) >> 28) & 3) == cases[i][5]);
    }
}

static void video_blank(void)
{
    const uint8_t palette[][4] = {
        { 0, 0, 0, 0 }, { 255, 0, 0, 0 }, { 255, 255, 255, 255 },
        { 255, 255, 0, 0 }, { 255, 0, 255, 0 }, { 255, 0, 0, 255 },
        { 17, 34, 51, 68 }
    };
    uint8_t reply[FRCX_REPLY];
    assert(counter(7) == 0);
    for (unsigned i = 0; i < 7; i++) {
        assert(ask(0x0402, palette[i], 4, reply) == 0);
        assert(counter(7) == ((i + 1) << 8 | (i + 1)));
    }
    assert(board.frcx.blank_argb == 0x11223344);
    /* Bad checksum and incorrect length cannot change the latched cover. */
    unsigned size = build(0x0402, palette[0], 4);
    frame[size - 1] ^= 1;
    write_sub(FRCX_SUB_COMMAND, frame, size);
    assert(status() == 0 && counter(7) == 0x707);
    assert(ask(0x0402, palette[0], 3, reply) == 0 && counter(7) == 0x707);
}

static void screen_power(void)
{
    uint8_t reply[FRCX_REPLY];
    const uint8_t off[] = {0}, on[] = {1}, unknown[] = {2, 0};
    uint32_t prior = counter(7);
    assert(ask(FRCX_DISPLAY_STATUS, NULL, 0, reply) == 1 && reply[0] == 1);
    assert(!ask(FRCX_DISPLAY, off, 1, reply));
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == 1);
    assert(ask(FRCX_DISPLAY_STATUS, NULL, 0, reply) == 1 && !reply[0]);
    unsigned size = build(FRCX_DISPLAY, on, 1);
    frame[size - 1] ^= 1;
    write_sub(FRCX_SUB_COMMAND, frame, size);
    assert(!status());
    assert(!ask(FRCX_DISPLAY, unknown, 1, reply));
    assert(!ask(FRCX_DISPLAY, unknown, 2, reply));
    assert(!ask(FRCX_DISPLAY, NULL, 0, reply));
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == 1);
    assert(!ask(FRCX_DISPLAY, on, 1, reply));
    assert(!sx7_get(board.video, FRCX_SCREEN, 4));
    assert(ask(FRCX_DISPLAY_STATUS, NULL, 0, reply) == 1 && reply[0] == 1);
    /* Off closes the video cover in black and on opens it. */
    assert(counter(7) == (((prior >> 8) + 2) << 8 | 1));
}

static void osd_requests(void)
{
    uint8_t reply[FRCX_REPLY], arg[69] = {0};
    uint32_t cover = counter(7);
    assert(!ask(FRCX_OSD_PLANE, arg, 1, reply));
    uint32_t off = board.frcx.osd_off_ms;
    assert(board.frcx.osd_plane == 1 && board.frcx.osd_off == 1);
    now += 10000000;
    arg[0] = 1;
    unsigned size = build(FRCX_OSD_PLANE, arg, 1);
    frame[size - 1] ^= 1;
    write_sub(FRCX_SUB_COMMAND, frame, size);
    assert(!status() && !board.frcx.osd_on);
    assert(!ask(FRCX_OSD_PLANE, arg, 2, reply) && !board.frcx.osd_on);
    assert(!ask(FRCX_OSD_PLANE, arg, 1, reply));
    assert(board.frcx.osd_plane == 2 && board.frcx.osd_on_ms - off >= 10);
    assert(!ask(FRCX_OSD_BLANK, arg, 4, reply));
    for (unsigned i = 0; i < 4; ++i) {
        arg[0] = (uint8_t[]){0, 1, 12, 42}[i];
        assert(!ask(FRCX_OSD_SOURCE, arg, sizeof(arg), reply));
        assert(board.frcx.osd_source == (i == 3 ? 0 : arg[0] + 1u));
    }
    assert(!board.frcx.screen_off && counter(7) == cover);
    const uint32_t expected[] = {7, FRCX_OSD_V1, 2, 1, 1, board.frcx.osd_on_ms, off, 0, 4, 1, 7};
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        assert(sx7_get(board.video, FRCX_OSD + 4 * i, 4) == expected[i]);
    }
}

static void checksum(uint8_t *block)
{
    block[127] = 0;
    for (unsigned i = 0; i < 127; ++i) {
        block[127] -= block[i];
    }
}

static void edid(void)
{
    uint8_t data[260] = {0, 1}, reply[260];
    uint8_t *e = data + 4, *ext = e + 128;
    memset(e + 1, 0xff, 6);
    e[126] = 1;
    checksum(e);
    /* 1080p120 in the video block and 2160p60 in the Y420-only list. */
    memcpy(ext, (uint8_t[]){2, 3, 10, 0, 0x42, 16, 63, 0xe2, 14, 97}, 10);
    checksum(ext);
    assert(ask(FRCX_SET_EDID, data, sizeof(data), reply) == 0);
    assert(ask(FRCX_GET_EDID, NULL, 0, reply) == sizeof(data));
    assert(!memcmp(reply, data, sizeof(data)));
    unsigned valid = SX7A_EDID_WRITTEN | SX7A_EDID_VALID | SX7A_EDID_1080_120;
    assert(sx7_get(board.video, SX7A_HDMI5_DISPLAY, 4) == (valid | SX7A_EDID_UHD60_420));
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_SET_EDID, data, 259));
    assert(status() == 0);
    data[0] = 1;
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_SET_EDID, data, 260));
    assert(status() == 0);
    data[0] = 0;
    assert(ask(FRCX_GET_EDID, NULL, 0, reply) == sizeof(data) && !memcmp(reply, data, 260));
    /* A distinct table must replace the 420-only result, not merge it. */
    memcpy(ext + 4, (uint8_t[]){0x42, 63, 97, 0xe2, 6, 4}, 6);
    checksum(ext);
    assert(ask(FRCX_SET_EDID, data, sizeof(data), reply) == 0);
    /* A short HDR block lacks the static metadata descriptor byte. */
    assert(board.frcx.caps.flags == (valid | SX7A_EDID_UHD60));
    ext[2] = 11;
    ext[7] = 0xe3;
    ext[10] = 0;
    checksum(ext);
    assert(ask(FRCX_SET_EDID, data, sizeof(data), reply) == 0);
    assert(board.frcx.caps.flags == (valid | SX7A_EDID_UHD60 | SX7A_EDID_PQ));
    SX7Edid cap;
    e[1]--;
    assert(sx7a_edid(&cap, e) == (SX7A_EDID_WRITTEN | SX7A_EDID_HEADER_ERROR));
    e[1]++;
    e[126]++;
    assert(sx7a_edid(&cap, e) == (SX7A_EDID_WRITTEN | SX7A_EDID_LAYOUT_ERROR));
    e[126]--;
    e[127]++;
    assert(sx7a_edid(&cap, e) == (SX7A_EDID_WRITTEN | SX7A_EDID_BASE_CHECKSUM));
    e[127]--;
    ext[127]++;
    assert(ask(FRCX_SET_EDID, data, sizeof(data), reply) == 0);
    /* The converter refuses a wrong checksum and keeps the table it has. */
    assert(board.frcx.caps.flags == (valid | SX7A_EDID_UHD60 | SX7A_EDID_PQ));
    ext[7] = 0xff;
    checksum(ext);
    assert(sx7a_edid(&cap, e) == (SX7A_EDID_WRITTEN | SX7A_EDID_BLOCK_ERROR));

    /* A capability map can precede a video block. Retain descriptor
     * numbers even when the simulator has no source for that VIC. */
    e[35] = 5;
    e[36] = 0xc0;
    e[38] = e[40] = 209;
    e[39] = 0xe8;
    e[41] = 0xfc;
    checksum(e);
    uint8_t blocks[] = {
        0xe2, 15, 4, 0x43, 191, 200, 97, 0xe3, 6, 12, 1,
        0x67, 0xd8, 0x5d, 0xc4, 1, 120, 128, 1,
        0x67, 3, 12, 0, 16, 0, 24, 60,
    };
    memcpy(ext + 4, blocks, sizeof(blocks));
    ext[2] = 4 + sizeof(blocks);
    ext[3] = 48;
    checksum(ext);
    assert(sx7a_edid(&cap, e) == (valid | SX7A_EDID_UHD60 | SX7A_EDID_UHD60_420 |
           SX7A_EDID_RGB10 | SX7A_EDID_Y444_10 | SX7A_EDID_Y420_10 | SX7A_EDID_HDR_TYPE1 |
           SX7A_EDID_PQ | SX7A_EDID_HLG | SX7A_EDID_SCDC | SX7A_EDID_Y422 | SX7A_EDID_Y444));
    assert(cap.clock_mhz == 600 && cap.pc == 0x3c005);
    assert(cap.vic[1] == (1u << 31) && cap.vic[3] == 2);
    assert(cap.y420[1] == 0 && cap.y420[3] == 2);
    ext[ext[2] - 2] = 8; /* DC_Y444 without DC_30 */
    checksum(ext);
    assert(!(sx7a_edid(&cap, e) & (SX7A_EDID_RGB10 | SX7A_EDID_Y444_10)));
    assert(cap.flags & SX7A_EDID_Y420_10);
    /* A map with no bitmap applies to all short descriptors. */
    ext[4] = 0xe1;
    ext[6] = 0;
    checksum(ext);
    assert((sx7a_edid(&cap, e) & SX7A_EDID_VALID) && cap.y420[1] == (1u << 31));
    ext[2]--;
    checksum(ext);
    assert(sx7a_edid(&cap, e) == (SX7A_EDID_WRITTEN | SX7A_EDID_BLOCK_ERROR));
    assert(!cap.clock_mhz && !cap.pc && !cap.vic[1] && !cap.y420[3]);

    /* M60-D1 audio descriptors. Reserved triplets precede LPCM. */
    static const uint8_t audio[] = {
        0x32, 0x57, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 7, 7, 0x15, 7, 0x50,
        0x83, 1, 0, 0
    };
    ext[2] = 4 + sizeof(audio);
    ext[3] = 64;
    memcpy(ext + 4, audio, sizeof(audio));
    checksum(ext);
    assert(sx7a_edid(&cap, e) & SX7A_EDID_BASIC_AUDIO);
    assert(cap.stereo == 0x1ff && cap.channels == 0x862 && cap.speakers == 1);
    assert(!ask(FRCX_SET_EDID, data, sizeof(data), reply));
    assert(board.frcx.caps.stereo == 0x1ff && board.frcx.caps.speakers == 1);
    SX7DdcReport reports[4] = {0};
    sx7a_report_edid(reports + 2, &cap);
    sx7a_ddc_mirror(board.video, 0x444, reports);
    assert(sx7_get(board.video, SX7A_RX_STEREO(2), 4) == (0x1ff | SX7A_OFFER_AC3 | SX7A_OFFER_EAC3));
    assert(!sx7_get(board.video, SX7A_RX_STEREO(0), 4));
    ++reports[2].begin;
    sx7a_ddc_mirror(board.video, 0x444, reports);
    assert(!sx7_get(board.video, SX7A_RX_STEREO(2), 4));
    sx7a_ddc_mirror(board.video, 0, reports);
    /* 32 kHz 16-bit, 48 kHz 24-bit, 44.1 kHz mono only. */
    ext[2] = 14;
    ext[3] = 0;
    memcpy(ext + 4, (uint8_t[]){0x29, 9, 1, 1, 9, 4, 4, 8, 2, 7}, 10);
    checksum(ext);
    assert(sx7a_edid(&cap, e) & SX7A_EDID_VALID);
    assert(cap.stereo == 0x101 && cap.channels == 2 && !cap.speakers);
    ext[2] = 9;
    ext[4] = 0x24; /* A truncated SAD does not advertise any depths. */
    checksum(ext);
    assert(sx7a_edid(&cap, e) & SX7A_EDID_VALID);
    assert(!cap.stereo && !cap.channels);
    ext[3] = 64;
    checksum(ext);
    assert(sx7a_edid(&cap, e) & SX7A_EDID_BASIC_AUDIO);
    assert(cap.stereo == 0x49 && cap.channels == 2);
    ext[127]++;
    assert(sx7a_edid(&cap, e) == (SX7A_EDID_WRITTEN | SX7A_EDID_CTA_CHECKSUM) && !cap.stereo);
}

static int32_t picture_value(unsigned index)
{
    frcx_report(&board.frcx, board.video);
    return (int32_t)sx7_get(board.video, FRCX_PICTURE + 8 + 4 * index, 4);
}

/* Messages as the stock picture menus send them, against the curves' ends. */
static void pictures(void)
{
    uint8_t reply[FRCX_REPLY], list[PICTURE_LONGEST] = {[2] = 24}, points[7 + 8 * 12] = {[3] = 4, [4] = 12, [6] = 5};

    assert(!ask(PICTURE_CONTRAST, (uint8_t[]){0, 100, 0}, 3, reply) && picture_value(0) == 1248);
    assert(!ask(PICTURE_SATURATION, (uint8_t[]){0, 0, 0}, 3, reply) && picture_value(1) == -64);
    assert(!ask(PICTURE_TINT, (uint8_t[]){0, 100, 0}, 3, reply) && picture_value(2) == -256);
    assert(!ask(PICTURE_BRIGHTNESS, (uint8_t[]){0, 0, 0}, 3, reply) && picture_value(3) == -320 && picture_value(5) == -320);
    /* The Color Tuner switches red off, then raises blue's offset. */
    assert(!ask(PICTURE_WHITE_ONE, (uint8_t[]){0, 0, 0, 0}, 4, reply) && picture_value(6) == -2048);
    assert(!ask(PICTURE_WHITE_ONE, (uint8_t[]){0, 0xff, 3, 5}, 4, reply) && picture_value(11) == 2047);
    assert(!ask(PICTURE_TUNER, (uint8_t[]){0, 0xf6, 0xff, 21}, 4, reply) && picture_value(14 + 15) == -40);
    assert(!ask(PICTURE_TUNER, (uint8_t[]){0, 100, 0, 9}, 4, reply) && picture_value(7) == 952);
    for (unsigned i = 0; i < 24; i++) {
        static const uint8_t order[24] = {0, 3, 1, 4, 2, 5, 0, 1, 2, 5, 6, 7, 10, 11, 12, 15, 16, 17, 18, 19, 20, 21, 22, 23};
        list[4 + 4 * i] = order[i];
        list[7 + 4 * i] = i < 6 ? 2 : 0;
    }
    list[6 + 4 * 7] = 3;
    assert(!ask(PICTURE_TUNER, list, sizeof(list), reply));
    assert(!picture_value(6) && !picture_value(7) && !picture_value(11) && !picture_value(29) && picture_value(15) == 12);
    points[7 + 2 * 1] = 40;
    points[7 + 2 * 3] = 40;
    points[7 + 24 + 2 * 3] = 40; /* green, which the mask leaves out */
    points[7 + 72 + 2 * 3] = 0xcc;
    assert(!ask(PICTURE_GAMMA, points, sizeof(points), reply) && picture_value(12) == 2 && picture_value(13) == 12);
    assert(picture_value(32 + 3) == 0xcc && picture_value(44 + 1) == 10 && picture_value(44 + 3) == 40 && !picture_value(56 + 3));
    assert(!ask(PICTURE_GAMMA, (uint8_t[]){0, 0, 0, 3, 0, 0, 7}, 7, reply) && !picture_value(12) && !picture_value(44 + 3));
    assert(!ask(PICTURE_GAMMA, points, 20, reply) && !picture_value(12));
}

static uint32_t backlight_word(unsigned index)
{
    return sx7_get(board.video, FRCX_BACKLIGHT + 4 * index, 4);
}

/* A made-up panel table. The real one comes from the guest. */
static void backlight(void)
{
    static const uint16_t words[BACKLIGHT_WORDS] = {
        [0] = 1000, 4000, 500, 2000,
        [4] = 100, 200, 300, 400, 500, 0, 1000, 2000, 3000, 4000,
        [46] = 1,
    };
    uint8_t reply[FRCX_REPLY], table[2 * BACKLIGHT_WORDS];
    for (unsigned i = 0; i < BACKLIGHT_WORDS; i++) {
        table[2 * i] = words[i];
        table[2 * i + 1] = words[i] >> 8;
    }
    assert(!ask(BACKLIGHT_LEVEL, (uint8_t[]){100}, 1, reply));
    assert(backlight_word(8) == BACKLIGHT_FULL && backlight_word(9) == 65536);
    assert(!ask(BACKLIGHT_TABLE, table, sizeof(table), reply));
    assert(!ask(BACKLIGHT_LEVEL, (uint8_t[]){50}, 1, reply) && backlight_word(8) == 2500);
    assert(ask(BACKLIGHT_READ, NULL, 0, reply) == sizeof(table) && !memcmp(reply, table, sizeof(table)));
    /* The sensor takes over with its first reading. */
    assert(!ask(BACKLIGHT_SENSOR, (uint8_t[]){1}, 1, reply) && backlight_word(8) == 2500);
    assert(!ask(BACKLIGHT_VALUE, (uint8_t[]){0xdc, 5}, 2, reply) && backlight_word(8) == 250);
    assert(!ask(BACKLIGHT_SENSOR, (uint8_t[]){0}, 1, reply) && backlight_word(8) == 2500);
    /* Clear Action has its own limits and twice the current here. */
    assert(!ask(BACKLIGHT_CURRENT, (uint8_t[]){0, 0, 0x80, 0, 0, 0x40}, 6, reply));
    assert(!ask(BACKLIGHT_CLEAR, (uint8_t[]){1}, 1, reply) && backlight_word(8) == 1250);
    assert(backlight_word(9) == 2 * ((1250u << 16) / BACKLIGHT_FULL));
    assert(!ask(BACKLIGHT_HDR, (uint8_t[]){1}, 1, reply) && backlight_word(8) == 2500);
    assert(!ask(BACKLIGHT_ZONES, (uint8_t[]){15}, 1, reply) && !backlight_word(5));
    assert(backlight_word(1) == BACKLIGHT_V1 && backlight_word(0) == backlight_word(10));
}

/* HDR halves the graphics layer. A named factor counts until the next HDR command. */
static void strength(void)
{
    uint8_t reply[FRCX_REPLY];
    static const struct { uint16_t command; uint8_t size, data[4]; uint32_t factor; } steps[] = {
        {BACKLIGHT_HDR, 1, {1}, 0x400}, {FRCX_OSD_STRENGTH, 4, {0x68, 6}, 0x668}, {BACKLIGHT_HDR, 1, {2}, 0x400},
        {FRCX_OSD_STRENGTH, 4, {0, 0, 1}, 0xfff}, {FRCX_OSD_STRENGTH, 4, {0}, 0}, {BACKLIGHT_HDR, 1, {0}, 0x800},
    };
    for (unsigned i = 0; i < sizeof(steps) / sizeof(*steps); i++) {
        assert(!ask(steps[i].command, steps[i].data, steps[i].size, reply));
        assert(sx7_get(board.video, FRCX_FACTOR, 4) == (FRCX_FACTOR_SET | steps[i].factor));
    }
}

static void hdmi5(void)
{
    uint8_t reply[FRCX_REPLY];
    sx7_put(board.video, SX7A_CABLES, 4, 15);
    assert(ask(0x053f, NULL, 0, reply) == 1 && !reply[0]);
    sx7_put(board.video, SX7A_CABLES, 4, 16);
    assert(ask(0x053f, NULL, 0, reply) == 1 && reply[0] == 1);
    assert(ask(0x0126, NULL, 0, reply) == 32);
    assert(reply[0] == 5 && reply[8] == 1);
    assert(sx7_get(board.video, SX7A_HDMI5_NOTE, 4) == 1);
    assert(ask(0x0126, NULL, 0, reply) == 32 && !memcmp(reply, (uint8_t[32]){0}, 32));
    for (unsigned i = 0; i < 9; i++) {
        sx7_put(board.video, SX7A_CABLES, 4, (i & 1) << 4);
        i2c_tick(&board, now);
    }
    assert(ask(0x0126, NULL, 0, reply) == 32);
    for (unsigned i = 0; i < 6; i++) {
        assert(reply[i] == 5 && reply[8 + i * 4] == (i & 1));
    }
    assert(ask(0x053f, NULL, 0, reply) == 1 && !reply[0]);
    assert(ask(0x0518, NULL, 0, reply) == 1 && !reply[0]); /* no video lock */
    assert(sx7_get(board.video, SX7A_HDMI5_NOTE, 4) == 7);
}

static void input_timing(void)
{
    uint8_t data[260] = {0, 1}, reply[FRCX_REPLY], input = 0;
    uint8_t *e = data + 4, *ext = e + 128;
    memset(e + 1, 0xff, 6);
    e[126] = 1;
    checksum(e);
    memcpy(ext, (uint8_t[]){2, 3, 11, 64, 0x43, 16, 5, 63, 0xe2, 14, 97}, 11);
    checksum(ext);
    assert(!ask(FRCX_SET_EDID, data, sizeof(data), reply));
    sx7_put(board.video, SX7A_CABLES, 4, SX7A_HDMI5_5V);
    uint32_t hd = SX7A_SOURCE_ON | 16, uhd = SX7A_SOURCE_ON | (3 << 9) | 97;
    sx7_put(board.video, SX7A_SOURCE(4), 4, hd);
    assert(ask(FRCX_PLL, NULL, 0, reply) == 1 && !reply[0]);
    assert(!ask(FRCX_MP_SOURCE, (uint8_t[]){6, 0, 0, 0, 0}, 5, reply));
    i2c_tick(&board, now);
    assert(board.frcx.drive_at && !board.frcx.hdmi.requested);
    assert(board.frcx.lock_at > board.frcx.drive_at && board.frcx.lock_at <= now + FRCX_LOCK_NS);
    now = board.frcx.lock_at;
    i2c_tick(&board, now - 1);
    assert(!board.frcx.hdmi.requested);
    i2c_tick(&board, now);
    now = board.frcx.hdmi.acquire;
    assert(now);
    i2c_tick(&board, now - 1);
    assert(!board.frcx.hdmi.stable);
    i2c_tick(&board, now);
    assert(sx7_get(board.video, SX7A_HDMI5_CLOCK, 4) == hd);
    unsigned address = SX7A_HDMI5_EDGES;
    assert(sx7_get(board.video, address + 4, 4) == ((5 << 16) | hd));
    assert(sx7_get(board.video, address + 8, 4) == 1);
    assert(sx7_get(board.video, address + 16, 4) == 0);
    now += 1000000000;
    i2c_tick(&board, now);
    assert(sx7_get(board.video, address + 8, 4) == 61);
    assert(sx7_get(board.video, address + 16, 4) == 1000000000);
    assert(sx7_get(board.video, address + 24, 4) == 2);
    assert(!sx7_get(board.video, SX7A_RX_EDGES, 4));
    assert(!sx7_get(board.video, SX7A_HDMI5_READ, 4));
    assert(ask(FRCX_CALLBACKS, NULL, 0, reply) == 32);
    assert(reply[0] == FRCX_SIGNAL && reply[1] == FRCX_HOTPLUG && reply[12] == 1);
    assert(sx7_get(board.video, SX7A_HDMI5_NOTE, 4) == 8);
    /* A request, even with a complete reply queued, is not a guest read.
     * Split header/data reads should count only once all bytes arrive. */
    uint32_t timing_reads = board.frcx.timing_reads;
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_INPUT, &input, 1));
    assert(!board.frcx.sampled && !sx7_get(board.video, SX7A_HDMI5_READ, 4));
    read_sub(FRCX_SUB_REPLY, reply, 16);
    assert(board.frcx.timing_reads == timing_reads);
    assert(!board.frcx.sampled && !sx7_get(board.video, SX7A_HDMI5_READ, 4));
    read_sub(FRCX_SUB_REPLY, reply + 16, 1);
    assert(board.frcx.timing_reads == timing_reads + 1);
    assert(board.frcx.sampled == hd && sx7_get(board.video, SX7A_HDMI5_READ, 4) == hd);
    assert(ask(FRCX_INPUT, &input, 1, reply) == 13);
    assert(!memcmp(reply, (uint8_t[13]){159, 0, 0, 128, 7, 56, 4, 1, 60}, 13));
    assert(sx7_get(board.video, SX7A_HDMI5_READ, 4) == hd);
    /* Basic audio offers 16-bit stereo only. No framing or packet
     * observations from the main receiver enter the converter reply. */
    sx7_put(board.video, SX7A_AUDIO_MODE(4), 4, 9);
    now = board.frcx.hdmi.next;
    i2c_tick(&board, now);
    assert(ask(FRCX_HDMI_STATUS, NULL, 0, reply) == 10);
    assert(!memcmp(reply, (uint8_t[10]){1, 1, 0, 0, 0, 0, 1}, 10));
    for (unsigned i = 0; i < 3; i++) {
        unsigned mode = 1 + i * 3;
        uint8_t khz = (uint8_t[]){32, 44, 48}[i];
        sx7_put(board.video, SX7A_AUDIO_MODE(4), 4, mode);
        now = board.frcx.hdmi.next;
        i2c_tick(&board, now);
        uint32_t report = hd | mode << 16 | (uint32_t)khz << 20 | 1u << 28;
        assert(sx7_get(board.video, SX7A_HDMI5_STATUS, 4) == report);
        uint32_t signal_reads = board.frcx.signal_reads;
        write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_HDMI_STATUS, NULL, 0));
        read_sub(FRCX_SUB_REPLY, reply, 13);
        assert(!(board.frcx.hdmi_status & FRCX_STATUS_READ));
        assert(board.frcx.signal_reads == signal_reads);
        /* The byte left unread comes before the next reply. */
        write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_WATCHDOG, NULL, 0));
        read_sub(FRCX_SUB_REPLY, reply, 6);
        assert(!reply[0] && reply[1] == FRCX_HEAD && reply[2] == sequence && reply[3] == 1);
        assert(ask(FRCX_HDMI_STATUS, NULL, 0, reply) == 10);
        assert(board.frcx.signal_reads == signal_reads + 1);
        assert(!memcmp(reply, (uint8_t[10]){1, 1, khz, 0, 0, 0, 1}, 10));
        assert(sx7_get(board.video, SX7A_HDMI5_STATUS, 4) == (report | FRCX_STATUS_READ));
    }
    /* A different source on the same cable does not toggle 5 V. */
    sx7_put(board.video, SX7A_SOURCE(4), 4, uhd);
    i2c_tick(&board, now);
    assert(!sx7_get(board.video, SX7A_HDMI5_CLOCK, 4));
    assert(!sx7_get(board.video, SX7A_HDMI5_STATUS, 4));
    assert(!sx7_get(board.video, address + 4, 4));
    assert(!sx7_get(board.video, address + 8, 4));
    assert(!sx7_get(board.video, SX7A_HDMI5_READ, 4));
    assert(ask(FRCX_INPUT, &input, 1, reply) == 13);
    assert(!memcmp(reply, (uint8_t[13]){0, 0, 0, 0xff, 0x0a, 0xff, 2, 1}, 13));
    now += 34000000;
    /* Discarding a byte in the FIFO cannot be repaired by reading
     * the rest of the reply. A fresh request can still succeed. */
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_INPUT, &input, 1));
    post(4, WRITE);
    post(8, FRCX_SUB_REPLY);
    run(FRCX_START, I2C_DONE);
    post(44, 1);
    post(4, READ);
    run(FRCX_START, I2C_DONE);
    run(FRCX_STOP, I2C_ENDED);
    read_sub(FRCX_SUB_REPLY, reply, 16);
    assert(!board.frcx.sampled);
    assert(ask(FRCX_INPUT, &input, 1, reply) == 13);
    assert(!memcmp(reply, (uint8_t[13]){97, 0, 0, 0, 15, 112, 8, 1, 60}, 13));
    assert(sx7_get(board.video, SX7A_HDMI5_READ, 4) == uhd);
    assert(ask(FRCX_HDMI_STATUS, NULL, 0, reply) == 10);
    assert(!memcmp(reply, (uint8_t[10]){1, 1, 48, 0, 0, 0, 5}, 10));
    assert(ask(FRCX_CALLBACKS, NULL, 0, reply) == 32);
    assert(reply[0] == FRCX_SIGNAL && reply[1] == FRCX_SIGNAL && !reply[2]);
    assert(sx7_get(board.video, SX7A_HDMI5_NOTE, 4) == 8);
    sx7_put(board.video, SX7A_SOURCE(4), 4, SX7A_SOURCE_ON | SX7A_ALT | 5);
    i2c_tick(&board, now);
    now += 34000000;
    assert(ask(FRCX_INPUT, &input, 1, reply) == 13);
    assert(!memcmp(reply, (uint8_t[13]){133, 0, 0, 128, 7, 28, 2, 1, 60}, 13));
    /* The final byte of an old response must not claim a measurement
     * of a different source that has since acquired lock. */
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_INPUT, &input, 1));
    read_sub(FRCX_SUB_REPLY, reply, 16);
    sx7_put(board.video, SX7A_SOURCE(4), 4, hd);
    i2c_tick(&board, now);
    now += 34000000;
    i2c_tick(&board, now);
    read_sub(FRCX_SUB_REPLY, reply + 16, 1);
    assert(board.frcx.hdmi.stable == hd && !board.frcx.sampled);
    assert(!sx7_get(board.video, SX7A_HDMI5_READ, 4));
    /* A PC size has no number, only its size. A DVI source has no sound. */
    sx7_put(board.video, SX7A_SOURCE(4), 4, SX7A_SOURCE_ON | 144);
    sx7_put(board.video, SX7A_FORMAT + 4, 4, SX7A_FORMAT_DVI);
    i2c_tick(&board, now);
    i2c_tick(&board, now);
    now += 40000000;
    i2c_tick(&board, now);
    assert(ask(FRCX_INPUT, &input, 1, reply) == 13);
    assert(!memcmp(reply, (uint8_t[13]){0, 0, 0, 0, 4, 0, 3, 1, 60}, 13));
    assert(ask(FRCX_HDMI_STATUS, NULL, 0, reply) == 10);
    assert(!memcmp(reply, (uint8_t[10]){0, 1, 0, 0, 0, 0, 1}, 10));
    sx7_put(board.video, SX7A_FORMAT + 4, 4, 0);
    /* Only the wish for low latency decides, not motion smoothing. */
    for (unsigned low = 0; low < 2; low++) {
        ask(FRCX_LOW_LATENCY, (uint8_t[]){low}, 1, reply);
        ask(0x0205, (uint8_t[]){4, 0, 0}, 3, reply);
        assert(frcx_latency(60, board.frcx.low_latency) == (low ? 10 : 85));
    }
    assert(frcx_latency(120, false) == 7 && frcx_latency(50, true) == 22);
    sx7_put(board.video, SX7A_CABLES, 4, 0);
    assert(ask(FRCX_PLL, NULL, 0, reply) == 1 && !reply[0]);
    assert(ask(FRCX_INPUT, &input, 1, reply) == 13 && !memcmp(reply, (uint8_t[13]){FRCX_NO_SIGNAL}, 13));
    assert(ask(FRCX_HDMI_STATUS, NULL, 0, reply) == 10 && !memcmp(reply, (uint8_t[10]){0}, 10));
    assert(!sx7_get(board.video, SX7A_HDMI5_STATUS, 4));
    sx7_put(board.video, SX7A_AUDIO_MODE(4), 4, 0);
    assert(!board.frcx.drive_at);
    assert(!sx7_get(board.video, SX7A_HDMI5_READ, 4));
}

static void check_monitor(void)
{
    const uint32_t main = 0x18010, hdmi5 = 0x58661;
    uint8_t clear[4] = {0}, black[4] = {255};
    uint8_t input[5] = {5}, reply[FRCX_REPLY];
    uint8_t ssr[10] = {0, 0, 2, 0, 2, 0, 128, 7, 56, 4};
    uint32_t *monitor = calloc(SX7A_PATTERN_MIB, 1048576);
    assert(monitor);
    board.frcx.monitor = monitor;
    sx7_put(board.video, SX7A_CABLES, 4, 17);
    sx7_put(board.video, SX7A_SOURCE(0), 4, main & 65535);
    sx7_put(board.video, SX7A_SOURCE(4), 4, hdmi5 & 65535);
    assert(!ask(FRCX_MP_SOURCE, input, sizeof(input), reply));
    assert(!ask(FRCX_SSR, ssr, sizeof(ssr), reply));
    assert(sx7_get(board.video, SX7A_FRC_SOURCE, 4) == 5);
    assert(sx7_get(board.video, SX7A_FRC_SIZE, 4) == (1080u << 16 | 1920));
    /* Neither the cover nor the settings command manufactures a source.
     * A previous unblank must not leak into the next acquisition. */
    assert(!ask(FRCX_VIDEO_BLANK, clear, 4, reply));
    assert(!monitor[0]);
    sx7_put(board.video, SX7A_RX_CLOCK, 4, main);
    sx7_put(board.video, SX7A_RX_READ, 4, main);
    i2c_tick(&board, now);
    assert(!monitor[0]);
    assert(!ask(FRCX_VIDEO_BLANK, black, 4, reply));
    assert(!monitor[0]);
    assert(!ask(FRCX_VIDEO_BLANK, clear, 4, reply));
    assert(monitor[0] == 1 && monitor[1] == main);
    assert(sx7_get(board.video, SX7A_FRC_ACTIVE, 4) == main);
    assert(monitor[SX7A_PATTERN_OFFSET / 4] == 0xffffffff);
    /* Decoded video replaces the main input while the cable stays locked.
     * HDMI returns with the capture route alone, under the same cover. */
    capture_route = SX7A_CAP_DECODER << 16 | 0x2110012;
    i2c_tick(&board, now);
    assert(!monitor[0] && !sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
    assert(board.frcx.accepted == main && sx7_get(board.video, SX7A_FRC_SOURCE, 4) == 5);
    capture_route = 7u << 16 | 0x2110012;
    i2c_tick(&board, now);
    assert(monitor[0] == 2 && sx7_get(board.video, SX7A_FRC_ACTIVE, 4) == main);
    /* Toggling motion must not synthesize edges, expose a different
     * receiver or cause a new lock. Ignore an incomplete report. */
    SX7Receiver test = {.stable = main & 65535, .port = 1, .edges = 1};
    uint32_t *row = monitor + SX7A_PATTERN_OFFSET / 4 + 1920 * 300;
    uint32_t bar = row[256], tag = monitor[2];
    monitor[5] = 1;
    sx7a_report_edges(board.video, SX7A_RX_EDGES, &test);
    i2c_tick(&board, now);
    assert(monitor[2] == tag && !monitor[3] && row[256] == bar);
    test.port = 0;
    sx7a_report_edges(board.video, SX7A_RX_EDGES, &test);
    i2c_tick(&board, now);
    assert(monitor[0] == 2 && monitor[2] == tag + 2 && monitor[3] == 1);
    assert(row[256] == 0xffffffff);
    sx7_put(board.video, SX7A_RX_EDGES + 36, 4, 0);
    sx7_put(board.video, SX7A_RX_EDGES + 8, 4, 50);
    i2c_tick(&board, now);
    assert(monitor[2] == tag + 2 && row[256] == 0xffffffff);
    test.edges = (UINT64_C(1) << 32) + 121;
    sx7a_report_edges(board.video, SX7A_RX_EDGES, &test);
    i2c_tick(&board, now);
    assert(monitor[0] == 2 && monitor[3] == 121 && monitor[4] == 1 && row[256] == bar);
    monitor[5] = 16;
    i2c_tick(&board, now);
    assert(monitor[0] == 2 && !monitor[3] && !monitor[4]);
    now += SX7A_PLUG_NS;
    i2c_tick(&board, now);
    now += 100000000;
    i2c_tick(&board, now);
    assert(!board.frcx.hdmi.stable && monitor[0] == 2);
    assert(!ask(FRCX_VIDEO_BLANK, black, 4, reply));
    input[0] = 6;
    assert(!ask(FRCX_MP_SOURCE, input, sizeof(input), reply));
    i2c_tick(&board, now);
    now = board.frcx.lock_at;
    for (unsigned i = 0; i < 3; i++) {
        i2c_tick(&board, now += 50000000);
    }
    assert(board.frcx.hdmi.stable);
    assert(!sx7_get(board.video, SX7A_FRC_SIZE, 4));
    assert(!ask(FRCX_VIDEO_BLANK, clear, 4, reply));
    assert(!monitor[0] && !sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_INPUT, clear, 1));
    read_sub(FRCX_SUB_REPLY, reply, 16);
    assert(!monitor[0] && !sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
    board.frcx.position = board.frcx.size; /* without the last byte */
    assert(ask(FRCX_INPUT, clear, 1, reply) == 13);
    assert(monitor[0] == 3 && monitor[1] == hdmi5);
    assert(monitor[3] && monitor[3] == board.frcx.hdmi.edges);
    assert(sx7_get(board.video, SX7A_FRC_ACTIVE, 4) == hdmi5);
    /* The guest names another color format than the source has, until it
     * chooses a source again. The format in use changes nothing. */
    uint32_t own = frcx_own_format(&board.frcx);
    assert(own == SX7A_COLOR(hdmi5) + 1 && sx7_get(board.video, FRCX_NAMED, 4) == own << 8);
    static const uint8_t formats[][3] = {{6, 0, 1}, {1, 3, 3}, {2, 2, 2}, {3, 4, 1}, {4, 1, 1}, {4, 0, 1}};
    for (unsigned i = 0; i < 6; i++) {
        ask(FRCX_DATA_FORMAT, formats[i], 1, reply);
        assert(!formats[i][1] || (sx7_get(board.video, FRCX_NAMED, 4) & 255) == formats[i][2]);
    }
    assert(!ask(FRCX_MP_SOURCE, input, sizeof(input), reply));
    assert(sx7_get(board.video, FRCX_NAMED, 4) == own << 8);
    assert(ask(FRCX_INPUT, clear, 1, reply) == 13);
    i2c_tick(&board, now);
    /* HDMI 5 enters the converter behind the capture block. */
    capture_route = SX7A_CAP_DECODER << 16;
    i2c_tick(&board, now);
    assert(monitor[0] == 3 && sx7_get(board.video, SX7A_FRC_ACTIVE, 4) == hdmi5);
    capture_route = 0;
    sx7_put(board.video, SX7A_CABLES, 4, 1);
    i2c_tick(&board, now);
    assert(!monitor[0] && !monitor[3] && !sx7_get(board.video, SX7A_FRC_ACTIVE, 4));

    /* On HDMI 1, changing only the rate can leave the old cover clear.
     * Neither the previous picture nor a new one may appear on that alone. */
    input[0] = 5;
    assert(!ask(FRCX_MP_SOURCE, input, sizeof(input), reply));
    assert(!ask(FRCX_VIDEO_BLANK, clear, 4, reply));
    assert(monitor[0] && monitor[1] == main);
    const uint32_t slower = 0x1801f; /* HDMI 1, 1080p50 */
    sx7_put(board.video, SX7A_SOURCE(0), 4, slower & 65535);
    i2c_tick(&board, now);
    assert(!monitor[0] && !sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
    sx7_put(board.video, SX7A_RX_CLOCK, 4, slower);
    sx7_put(board.video, SX7A_RX_READ, 4, slower);
    i2c_tick(&board, now);
    assert(!board.frcx.blank_argb && !monitor[0] && !sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
    assert(!ask(FRCX_VIDEO_BLANK, clear, 4, reply));
    assert(monitor[0] && monitor[1] == slower);
    assert(!ask(FRCX_MP_SOURCE, input, 1, reply));
    assert(!sx7_get(board.video, SX7A_FRC_SOURCE, 4));
    board.frcx.monitor = NULL;
    free(monitor);
}

/* The receiver of HDMI 5 runs while it is shown, and behind another source
 * for 5 s after a wake command, which unplugs the device for 0.8 s. */
static void hidden_input(void)
{
    uint8_t reply[FRCX_REPLY];
    SX7Frcx *f = &board.frcx;
    sx7_put(board.video, SX7A_CABLES, 4, SX7A_HDMI5_5V);
    assert(!ask(FRCX_MP_SOURCE, (uint8_t[]){6, 0, 0, 0, 0}, 5, reply));
    i2c_tick(&board, now);
    now += FRCX_LOCK_NS;
    for (unsigned i = 0; i < 2; i++) {
        i2c_tick(&board, now);
        now += SX7A_PLUG_NS;
    }
    assert(f->hdmi.stable);
    assert(!ask(FRCX_MP_SOURCE, (uint8_t[]){5, 0, 0, 0, 0}, 5, reply));
    i2c_tick(&board, now);
    assert(!f->hdmi.stable);
    assert(!ask(FRCX_HDMI_ON, NULL, 0, reply));
    int64_t woken = f->wake_until - FRCX_WAKE_NS;
    i2c_tick(&board, now = woken + FRCX_UNPLUG_NS);
    assert(!f->hdmi.requested);
    i2c_tick(&board, now += SX7A_PLUG_NS);
    assert(!f->hdmi.requested);
    i2c_tick(&board, now = f->lock_at);
    i2c_tick(&board, now += SX7A_PLUG_NS);
    assert(f->hdmi.stable);
    i2c_tick(&board, now = woken + FRCX_WAKE_NS);
    assert(!f->hdmi.stable && !f->hdmi_on);
    sx7_put(board.video, SX7A_CABLES, 4, 0);
    i2c_tick(&board, now);
}

/* With the main chip shown, 0x0506 describes the raster that it sends to the
 * converter and not HDMI 5. PLL selector and family as the firmware sets them. */
static void main_timing(void)
{
    static const struct { uint32_t lines, columns; uint8_t selector, answer[13]; } cases[] = {
        {1121, 2208, 2, {0x9f, 0, 0, 128, 7, 56, 4, 1, 60}}, {1121, 2208, 1, {0x9f, 0, 0, 128, 7, 56, 4, 1, 120}},
        {1345, 2208, 2, {0x9f, 0, 0, 128, 7, 56, 4, 1, 50}}, {2250, 4400, 0, {0x61, 0, 0, 0, 15, 112, 8, 1, 60}},
        {1210, 2208, 2, {0, 0, 0, 0xff, 10, 0xff, 2, 1}}, {2250, 4400, 2, {FRCX_NO_SIGNAL}},
    };
    uint8_t reply[FRCX_REPLY], input = 0;
    assert(!ask(FRCX_MP_SOURCE, (uint8_t[]){5, 0, 0, 0, 0}, 5, reply));
    board.frcx.bus = board.registers;
    panel_family = 98;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        panel_total = (cases[i].lines - 1) << 16 | (cases[i].columns - 1);
        panel_select = cases[i].selector << 3;
        assert(ask(FRCX_INPUT, &input, 1, reply) == 13 && !memcmp(reply, cases[i].answer, 13));
        /* The color format on the lines comes from the same chip. */
        panel_color = i & 1;
        i2c_tick(&board, now);
        assert(sx7_get(board.video, FRCX_NAMED, 4) == (i == 5 ? 0 : i & 1 ? 1 : 3) << 8);
    }
    /* The right number of lanes shows a picture, any other none. After a
     * change of the number the converter has to measure the lanes first. */
    static const uint8_t needed[] = {2, 4, 2, 8}, lanes[] = {2, 4, 8};
    for (unsigned i = 0; i < 4 * 3; i++) {
        uint8_t message[] = {lanes[i % 3], 0, 0};
        bool right = message[0] == needed[i / 3];
        panel_total = (cases[i / 3].lines - 1) << 16 | (cases[i / 3].columns - 1);
        panel_select = cases[i / 3].selector << 3;
        assert(!ask(FRCX_LANES, message, 3, reply));
        if (i) {
            assert(ask(FRCX_INPUT, &input, 1, reply) == 13 && reply[0] == FRCX_NO_SIGNAL);
            assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_MAIN_LOST);
            assert((sx7_get(board.video, FRCX_LINE, 4) & 255) == (FRCX_UNMEASURED | message[0]));
            /* Neither the same number again nor a measurement of another one helps. */
            assert(!ask(FRCX_LANES, message, 3, reply));
            assert(!ask(FRCX_MEASURE_LANES, (uint8_t[]){5, message[0] ^ 6, 0}, 3, reply));
            assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_MAIN_LOST);
            assert(!ask(FRCX_MEASURE_LANES, (uint8_t[]){5, message[0] | (i & 1) << 7, 0}, 3, reply));
        }
        assert(ask(FRCX_INPUT, &input, 1, reply) == 13 && reply[0] == (right ? cases[i / 3].answer[0] : FRCX_NO_SIGNAL));
        assert(sx7_get(board.video, FRCX_SCREEN, 4) == (right ? 0 : FRCX_MAIN_LOST));
        assert((sx7_get(board.video, FRCX_LINE, 4) & 0xffff) == (uint32_t)(needed[i / 3] << 8 | message[0]));
    }
    /* A new raster can need other lanes without any command. */
    assert(!sx7_get(board.video, FRCX_SCREEN, 4));
    panel_total = (cases[0].lines - 1) << 16 | (cases[0].columns - 1);
    panel_select = cases[0].selector << 3;
    i2c_tick(&board, now);
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_MAIN_LOST);
    /* Without HDMI at startup, the menu still reaches the converter on
     * layer 2 while it expects eight lanes for a two-lane raster. */
    assert((sx7_get(board.video, FRCX_LINE, 4) & 0xffff) == (2 << 8 | 8));
    assert(ask(FRCX_INPUT, &input, 1, reply) == 13 && reply[0] == FRCX_NO_SIGNAL);
    assert(!ask(FRCX_DISPLAY, (uint8_t[]){0}, 1, reply));
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_SCREEN_OFF);
    assert(!ask(FRCX_DISPLAY, (uint8_t[]){1}, 1, reply));
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_MAIN_LOST);
    /* HDMI 5 does not use these lines. */
    assert(!ask(FRCX_MP_SOURCE, (uint8_t[]){6, 0, 0, 0, 0}, 5, reply));
    assert(!sx7_get(board.video, FRCX_SCREEN, 4));
    board.frcx.lanes = 0;
    board.frcx.bus = NULL;
}

static void check_picture(void)
{
    /* Independent known points on the two limited-range matrices. */
    for (unsigned hd = 0; hd <= 1; ++hd) {
        SX7YC red = sx7a_encode_yc(0xffff0000, hd);
        assert(red.y == (hd ? 63 : 81) && red.cb == (hd ? -26 : -38) && red.cr == 112);
        assert(sx7a_decode_yc(16, 0, 0, hd) == 0xff000000);
        assert(sx7a_decode_yc(235, 0, 0, hd) == 0xffffffff);
        assert(sx7a_limited_rgb(255) == 255 && sx7a_limited_rgb(0) == 0);
    }
    /* Equal-luma alternating chroma, first across then down. */
    const uint32_t r = 0xffff0000, g = 0xff004c00;
    uint32_t horizontal[] = {r, g}, top[] = {r, r}, bottom[] = {g, g};
    sx7a_sample_rows(horizontal, NULL, 2, 0x8410);
    assert(horizontal[0] != horizontal[1]);
    horizontal[0] = r;
    horizontal[1] = g;
    sx7a_sample_rows(horizontal, NULL, 2, 0x8210);
    assert(horizontal[0] == horizontal[1]);
    sx7a_sample_rows(top, NULL, 2, 0x8210);
    sx7a_sample_rows(bottom, NULL, 2, 0x8210);
    assert(top[0] != bottom[0]);
    top[0] = top[1] = r;
    bottom[0] = bottom[1] = g;
    sx7a_sample_rows(top, bottom, 2, 0x8661);
    assert(top[0] == bottom[0]);

    size_t max = SX7A_PATTERN_WIDTH * SX7A_PATTERN_HEIGHT;
    uint32_t *pixels = malloc((max + 1) * sizeof(*pixels));
    assert(pixels);
    assert(!sx7a_pattern(pixels, max, 4, 0x8061));
    assert(!sx7a_pattern(pixels, max, 0, 0x8000));
    assert(!sx7a_pattern(pixels, max, 5, 0x8010));
    /* Every supported raster, encoding and timing, including all
     * high-rate UHD modes and non-square SD interlaced pixels. */
    for (unsigned w = 0x8000; w < 0x8800; ++w) {
        if (!sx7a_source_valid(0, w)) {
            continue;
        }
        const SX7Timing *m = SX7A_MODE(w);
        unsigned width = sx7a_active_width(m);
        size_t size = (size_t)width * m->height;
        assert(size <= max && !sx7a_pattern(pixels, size - 1, 0, w));
        pixels[size] = 0x12345678;
        assert(sx7a_pattern(pixels, size, 0, w));
        assert(pixels[0] == 0xffffffff && pixels[size - 1] == 0xffffffff);
        assert(pixels[size] == 0x12345678);
        assert(pixels[(m->height / 4) * width + width / 10] == 0xffbfbfbf);
        assert(pixels[(m->height / 4) * width + width * 9 / 10] == 0xff000000);
        /* Check both extremes, the turn and exact static restoration.
         * Sample a complete row from the original bars as reference. */
        uint32_t *line = pixels + (m->height / 4 + 4) * width;
        uint32_t *clean = pixels + (m->height / 8) * width;
        sx7a_move_target(pixels, 0, w, 0, 1);
        assert(memcmp(line, clean, width * 4));
        sx7a_move_target(pixels, 0, w, 1, 121);
        assert(!memcmp(line, clean, width / 2 * 4));
        sx7a_move_target(pixels, 0, w, 121, 240);
        sx7a_move_target(pixels, 0, w, 240, 0);
        assert(!memcmp(line, clean, width * 4) && pixels[size] == 0x12345678);
    }
    free(pixels);
}

static void light_register(uint8_t reg, uint8_t data, uint8_t result)
{
    post(4, 0x88);
    post(8, reg);
    post(8, data);
    run(LIGHT_START, result);
    if (result == I2C_DONE) {
        run(LIGHT_STOP, I2C_ENDED);
    }
}

static uint8_t light_channel(uint8_t reg)
{
    post(4, 0x88);
    post(8, reg);
    run(LIGHT_START, I2C_DONE);
    post(44, 1);
    post(4, 0x89);
    assert(!board.light.available);
    run(LIGHT_START, I2C_DONE);
    assert(board.light.reading && board.light.available);
    uint8_t value = light_pop(&board.light, board.video);
    assert(light_pop(&board.light, board.video) == 0xff);
    run(LIGHT_STOP, I2C_ENDED);
    assert(!board.light.reading && !board.light.available);
    return value;
}

static void test_light(void)
{
    const uint8_t nack = I2C_DONE | I2C_NACK;
    const uint32_t absent = I2C_MISSING + (LIGHT_PORT * 256u + 0x88) * 4u;
    assert(!light_present(0) && !light_present(LIGHT_PRESENT | 4096));
    light_register(1, 0x42, nack);
    assert(sx7_get(board.video, absent, 4) == 1 && !board.light.configured);
    sx7_put(board.video, LIGHT_INPUT, 4, LIGHT_PRESENT | 0xabc);
    post(4, 0x89);
    post(44, 1);
    run(LIGHT_START, nack); /* No pointer or configuration yet. */
    light_register(6, 0, nack); /* Output is read only. */
    light_register(1, 0, nack); /* Unsupported configuration. */
    post(4, 0x88);
    post(8, 1);
    post(8, 0x42);
    post(8, 0);
    run(LIGHT_START, nack);
    assert(sx7_get(board.video, LIGHT_ERRORS, 4) == 4);
    assert(!sx7_get(board.video, LIGHT_WRITES, 4));
    static const uint8_t init[] = {0x42, 0, 0, 240, 255}; /* own alarm limits */
    for (unsigned i = 0; i < sizeof(init); ++i) {
        assert(!board.light.configured);
        light_register(i + 1, init[i], I2C_DONE);
    }
    assert(board.light.configured && sx7_get(board.video, LIGHT_INITS, 4) == 1);
    assert(sx7_get(board.video, LIGHT_WRITES, 4) == 5);
    assert(light_channel(7) == 0xa);
    assert(!sx7_get(board.video, LIGHT_LAST, 4));
    sx7_put(board.video, LIGHT_INPUT, 4, LIGHT_PRESENT); /* Change during a pair. */
    status(); /* Another device on i2c-1. */
    assert(light_channel(6) == 0xbc);
    assert(sx7_get(board.video, LIGHT_LAST, 4) == (LIGHT_PRESENT | 0xabc));
    light_register(2, 0, I2C_DONE);
    assert(light_channel(7) == 0 && light_channel(6) == 0);
    assert(sx7_get(board.video, LIGHT_LAST, 4) == LIGHT_PRESENT);
    sx7_put(board.video, LIGHT_INPUT, 4, LIGHT_PRESENT | 4095);
    assert(light_channel(7) == 15 && light_channel(6) == 255);
    assert(sx7_get(board.video, LIGHT_WRITES, 4) == 6);
    assert(sx7_get(board.video, LIGHT_PAIRS, 4) == 3);
    assert(sx7_get(board.video, LIGHT_READS, 4) == 6);
    assert(sx7_get(board.video, LIGHT_LAST, 4) == (LIGHT_PRESENT | 4095));
    /* A second high-byte request abandoned before reading its FIFO
     * must not combine with an earlier high byte. */
    assert(light_channel(7) == 15);
    sx7_put(board.video, LIGHT_INPUT, 4, LIGHT_PRESENT | 0x123);
    post(4, 0x89);
    post(44, 1);
    run(LIGHT_START, I2C_DONE);
    run(LIGHT_STOP, I2C_ENDED);
    sx7_put(board.video, LIGHT_INPUT, 4, LIGHT_PRESENT | 0x456);
    assert(light_channel(6) == 0x56);
    assert(sx7_get(board.video, LIGHT_PAIRS, 4) == 3);
    assert(sx7_get(board.video, LIGHT_LAST, 4) == (LIGHT_PRESENT | 4095));
    light_register(1, 0x42, I2C_DONE);
    assert(!sx7_get(board.video, LIGHT_LAST, 4));
    post(4, 0x89);
    post(44, 2);
    run(LIGHT_START, nack); /* Only single-byte reads have been established. */
    assert(!board.light.reading && sx7_get(board.video, LIGHT_ERRORS, 4) == 5);
    assert(sx7_get(board.video, absent, 4) == 1 && !sx7_get(board.video, absent + 4, 4));
    post(4, 0x88);
    post(8, 7);
    post(0, I2C_ENABLE | LIGHT_START);
    assert(board.i2c_due[LIGHT_PORT] == now + 180000);
    post(0, 0);
    assert(!board.i2c_due[LIGHT_PORT] && !board.light.command && !lines[IRQ]);
}

/* Turning the display on or off sets the video cover. The panel's own power
 * does not come back without a new start of the converter. */
static void check_panel_power(void)
{
    uint8_t reply[FRCX_REPLY], arg[4] = {0xff, 0, 0, 0xff};
    ask(FRCX_VIDEO_BLANK, arg, 4, reply);
    assert(board.frcx.blank_argb == 0xff0000ffu);
    ask(FRCX_DISPLAY, (uint8_t[]){1}, 1, reply);
    assert(!board.frcx.blank_argb);
    ask(FRCX_DISPLAY, (uint8_t[]){0}, 1, reply);
    ask(FRCX_VIDEO_BLANK, arg, 4, reply);
    assert(board.frcx.blank_argb == 0xff000000u);
    ask(FRCX_LAMPS, (uint8_t[]){50}, 1, reply);
    ask(FRCX_POWER_OFF, (uint8_t[]){0}, 1, reply);
    assert(sx7_get(board.video, FRCX_PANEL, 4) == 50u << 8);
    ask(FRCX_POWER_OFF, (uint8_t[]){1}, 1, reply);
    ask(FRCX_DISPLAY, (uint8_t[]){1}, 1, reply);
    assert(sx7_get(board.video, FRCX_PANEL, 4) == (1 | 50u << 8) && sx7_get(board.video, FRCX_SCREEN, 4) == 1);
}

/* The controller's reset line. A held converter refuses its address. After
 * the release only the saved settings are left, and the start takes time. */
static void check_reset(void)
{
    static SX7ConverterFlash flash;
    uint8_t reply[FRCX_REPLY], table[2 * BACKLIGHT_WORDS] = {1};
    SX7Frcx *f = &board.frcx;
    uint32_t rejected = f->rejected;
    assert(!frcx_reset_line(f, 0, board.video, now) && !frcx_reset_line(f, ~0u, board.video, now));
    f->flash = &flash;
    ask(BACKLIGHT_TABLE, table, sizeof(table), reply);
    ask(FRCX_CHECKSUM_SET, (uint8_t[]){1, 2, 3, 4}, 4, reply);
    ask(FRCX_SAVE, NULL, 0, reply);
    ask(FRCX_CHECKSUM_SET, (uint8_t[]){9, 9, 9, 9}, 4, reply);
    assert(f->polls && f->panel_off && f->slots[0].count);

    assert(frcx_reset_line(f, ~FRCX_RESET_PIN, board.video, now));
    frcx_report(f, board.video);
    assert(sx7_get(board.video, FRCX_PANEL, 4) == 3 && sx7_get(board.video, FRCX_SCREEN, 4) == 1);
    f->command = FRCX_START;
    f->wire = FRCX_ADDRESS << 1;
    assert(!frcx_finish(f, now) && f->rejected == rejected);

    assert(frcx_reset_line(f, ~0u, board.video, now) && !f->slots[0].count);
    frcx_report(f, board.video);
    assert(sx7_get(board.video, FRCX_PANEL, 4) == 1u << 16 && !sx7_get(board.video, FRCX_SCREEN, 4));
    /* Commands wait until the start is over, as far as there is room. */
    uint32_t frames = f->frames;
    unsigned writes = f->flash_writes;
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_DISPLAY, (uint8_t[]){0}, 1));
    for (unsigned i = 0; i < 4; i++) {
        write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_ECHO, (uint8_t[]){0xa0 + i}, 1));
    }
    assert(!status() && f->frames == frames && !f->screen_off);
    now += FRCX_START_NS;
    i2c_tick(&board, now);
    assert(f->frames == frames + 4 && f->screen_off && status() == 0xa2);
    assert(ask(FRCX_BOOT_STATUS, NULL, 0, reply) == 1 && reply[0] == FRCX_BOOT_OVER);
    assert(ask(FRCX_WATCHDOG, NULL, 0, reply) == 1 && reply[0] == 1);
    assert(ask(FRCX_CHECKSUM, NULL, 0, reply) == 4 && !memcmp(reply, "\1\2\3\4", 4));

    /* The panel's number is known from the start. The same platform again
     * does not write the flash, every save does. */
    assert(ask(FRCX_PARAMETERS, (uint8_t[]){1, 4}, 2, reply) == 3 && reply[0] == 1 && reply[1] == 4 && reply[2] == 27);
    for (unsigned i = 0; i < 4; i++) {
        ask(FRCX_PLATFORM, (uint8_t[]){i < 3 ? 2 : 3}, 1, reply);
    }
    ask(FRCX_SAVE, NULL, 0, reply);
    ask(FRCX_SAVE, NULL, 0, reply);
    assert(f->flash_writes == writes + 4 && sx7_get(board.video, FRCX_LINE, 4) >> 16 == f->flash_writes);
}

/* The Hub uses the converter's independent menu. The HDMI receiver can
 * remain locked even when the main chip has stopped sending its raster. */
static void hub_input(void)
{
    static const struct { uint16_t word; uint8_t selector, lanes, format, rate; } paths[] = {
        {0x8010, 2, 2, 0x9f, 60}, {0x803f, 1, 4, 0x9f, 120}, {0x8061, 0, 8, 0x61, 60}
    };
    uint8_t reply[FRCX_REPLY], input = 0;
    board.frcx = (SX7Frcx){.bus = board.registers};
    panel_family = 98;
    panel_total = 0;
    sx7_put(board.video, SX7A_CABLES, 4, 0);
    assert(!ask(FRCX_MP_SOURCE, (uint8_t[]){5, 0, 0, 0, 0}, 5, reply));
    assert(!ask(FRCX_OSD_PLANE, (uint8_t[]){1}, 1, reply));
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_MAIN_LOST);
    assert(!sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
    sx7_put(board.video, SX7A_CABLES, 4, 1);
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t key = 0x10000 | paths[i].word;
        uint8_t lanes = paths[i].lanes;
        sx7_put(board.video, SX7A_SOURCE(0), 4, paths[i].word);
        sx7_put(board.video, SX7A_RX_CLOCK, 4, key);
        sx7_put(board.video, SX7A_RX_READ, 4, key);
        panel_total = lanes == 8 ? 2249u << 16 | 4399 : 1120u << 16 | 2207;
        panel_select = paths[i].selector << 3;
        assert(!ask(FRCX_LANES, &lanes, 1, reply));
        assert(!ask(FRCX_MEASURE_LANES, (uint8_t[]){5, lanes, 0}, 3, reply));
        assert(!ask(FRCX_VIDEO_BLANK, (uint8_t[4]){0}, 4, reply));
        assert(sx7_get(board.video, SX7A_FRC_ACTIVE, 4) == key);
        uint32_t timing = panel_total;
        panel_total = 0;
        for (unsigned minute = 0; minute <= 60; ++minute) {
            i2c_tick(&board, now += minute ? 60000000000LL : 1);
            assert(ask(FRCX_INPUT, &input, 1, reply) == 13 && reply[0] == FRCX_NO_SIGNAL);
            assert(sx7_get(board.video, SX7A_RX_CLOCK, 4) == key && board.frcx.osd_plane == 2);
            assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_MAIN_LOST);
            assert(!sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
        }
        /* Keep a black cover until the correct timing has been confirmed. */
        assert(!ask(FRCX_VIDEO_BLANK, (uint8_t[4]){255}, 4, reply));
        panel_total = timing;
        i2c_tick(&board, ++now);
        assert(ask(FRCX_INPUT, &input, 1, reply) == 13);
        assert(reply[0] == paths[i].format && reply[8] == paths[i].rate);
        assert(!sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
        assert(!ask(FRCX_VIDEO_BLANK, (uint8_t[4]){0}, 4, reply));
        assert(!sx7_get(board.video, FRCX_SCREEN, 4));
        assert(sx7_get(board.video, SX7A_FRC_ACTIVE, 4) == key);
    }

    /* Standby, reset, then start the menu before selecting lanes. Keep
     * HDMI connected and explicitly open the cover to detect leaks. */
    assert(!ask(FRCX_POWER_OFF, (uint8_t[]){1}, 1, reply));
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_SCREEN_OFF);
    assert(frcx_reset_line(&board.frcx, ~FRCX_RESET_PIN, board.video, now));
    panel_total = 0;
    assert(frcx_reset_line(&board.frcx, ~0u, board.video, now));
    i2c_tick(&board, now += FRCX_START_NS);
    assert(!ask(FRCX_MP_SOURCE, (uint8_t[]){5, 0, 0, 0, 0}, 5, reply));
    assert(!ask(FRCX_OSD_PLANE, (uint8_t[]){1}, 1, reply));
    assert(!ask(FRCX_VIDEO_BLANK, (uint8_t[4]){0}, 4, reply));
    assert(board.frcx.accepted == 0x18061 && board.frcx.osd_plane == 2);
    assert(sx7_get(board.video, FRCX_SCREEN, 4) == FRCX_MAIN_LOST);
    assert(!sx7_get(board.video, SX7A_FRC_ACTIVE, 4));
}

int main(void)
{
    SX7Frcx *f = &board.frcx;
    const uint8_t nack = I2C_DONE | I2C_NACK;
    uint8_t reply[FRCX_REPLY + 1], bytes[300];
    for (unsigned i = 0; i < 160; i++) {
        board.irq[i] = i;
    }
    now = INT64_MAX - 90000;
    assert(i2c_complete_at(0) == INT64_MAX && i2c_complete_at(32) == INT64_MAX);
    now = 1;
    /* Another address on the converter's port stays unattached. */
    post(4, 0x38);
    post(8, FRCX_SUB_COMMAND);
    post(0, I2C_ENABLE | FRCX_START);
    int64_t due = now + 90000;
    assert(sx7a_i2c_deadline(&board, now, now + SX7A_POLL_NS) == due);
    assert(sx7a_i2c_deadline(&board, now, due - 1) == due - 1);
    f->hdmi.acquire = now + 17;
    assert(sx7a_i2c_deadline(&board, now, due) == now + 17);
    f->hdmi.acquire = 0;
    now = due - 1;
    sx7a_i2c_access(&board, PORT + 12);
    assert(!lines[IRQ]);
    now = due;
    sx7a_i2c_access(&board, PORT + 4096 + 12);
    assert(!lines[IRQ]);
    sx7a_i2c_access(&board, PORT + 12);
    assert(lines[IRQ] && sx7_get(board.registers, PORT + 12, 1) == nack);
    post(12, 15);
    i2c_tick(&board, now);
    assert(!lines[IRQ] && !board.i2c_due[FRCX_PORT]);
    assert(!f->active && !f->rejected && !f->count);
    uint32_t missing = I2C_MISSING + (FRCX_PORT * 256u + 0x38) * 4u;
    assert(sx7_get(board.video, missing, 4) == 1);
    post(4, 0x39);
    post(0, FRCX_START); /* Disabled master. */
    assert(!sx7_get(board.video, missing + 4, 4));
    run(FRCX_START, nack);
    assert(sx7_get(board.video, missing + 4, 4) == 1);
    assert(sx7_get(board.video, missing, 4) == 1);
    sx7_put(board.video, missing + 4, 4, UINT32_MAX);
    run(FRCX_START, nack);
    assert(sx7_get(board.video, missing + 4, 4) == UINT32_MAX);
    assert(status() == 0);

    /* The echo returns its one byte through the status register. */
    const uint8_t echo = 0xa5;
    sequence = 0xfe;
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_ECHO, &echo, 1));
    assert(frame[1] == 0xff && status() == 0xa5 && f->echoes == 1);

    /* Boot is over. The reply is a stream that separate reads continue. */
    sequence = 0;
    assert(ask(FRCX_BOOT_STATUS, NULL, 0, reply) == 1 && reply[0] == FRCX_BOOT_OVER);
    read_sub(FRCX_SUB_REPLY, reply, 2);
    assert(!reply[0] && !reply[1]);

    /* Read back a command's last parameters, before and after it arrives. */
    const uint8_t splash[] = {0x0c, 0x01}, mode[] = {2, 10};
    assert(ask(FRCX_PARAMETERS, splash, 2, reply) == 2 && reply[0] == 0x0c && reply[1] == 0x01);
    assert(ask(0x010c, mode, 2, reply) == 0);
    assert(ask(FRCX_PARAMETERS, splash, 2, reply) == 4 && reply[2] == 2 && reply[3] == 10);

    /* Other requests are answered with zeros at the size the host reads. */
    memset(reply, 0x55, sizeof(reply));
    assert(ask(0x0107, NULL, 0, reply) == 8);
    assert(sx7_get(board.video, FRCX_ACTIVITY, 4) == FRCX_ACTIVITY_V1);
    assert(f->placeholders == 1 && sx7_get(board.video, FRCX_ACTIVITY + 16, 4) == 1);
    for (unsigned i = 0; i < 8; i++) {
        assert(!reply[i]);
    }
    assert(reply[8] == 0x55);
    assert(ask(0x0515, NULL, 0, reply) == 260 && !reply[259]);
    assert(ask(0x050e, mode, 2, reply) == 0);

    /* A frame longer than one FIFO arrives in NEXT parts. */
    for (unsigned i = 0; i < sizeof(bytes); i++) {
        bytes[i] = i * 7;
    }
    assert(ask(0x1036, bytes, sizeof(bytes), reply) == 0 && f->frames == 9 && !f->malformed);

    /* A damaged frame is ignored. */
    unsigned size = build(0x0107, NULL, 0);
    frame[size - 1] ^= 1;
    write_sub(FRCX_SUB_COMMAND, frame, size);
    assert(status() == 0 && f->malformed == 1 && f->frames == 9);
    read_sub(FRCX_SUB_REPLY, reply, 1);
    assert(!reply[0]);
    write_sub(FRCX_SUB_COMMAND, frame, 3);
    size = build(0x0107, NULL, 0);
    write_sub(FRCX_SUB_COMMAND, frame, size - 1);
    assert(f->malformed == 3 && status() == 0);
    /* Bytes written to another sub-address are not a command. */
    write_sub(FRCX_SUB_REPLY, frame, size);
    assert(f->malformed == 3 && f->frames == 9);

    /* The host page carries numbers, sizes and counts in arrival order. */
    assert(counter(0) == 9 && counter(1) == 1 && counter(2) == 3 && counter(3) == f->status_reads);
    assert(counter(4) == f->reply_bytes && counter(5) == 0 && counter(6) == 0);
    record(0, FRCX_BOOT_STATUS, 0, 0, 1);
    record(1, FRCX_PARAMETERS, 0x010c, 2, 2);
    record(2, 0x010c, 0, 2, 1);
    record(3, 0x0107, 0, 0, 1);
    record(6, 0x1036, 0, sizeof(bytes), 1);
    record(7, 0, 0, 0, 0);

    /* NEXT needs an open message. Disabling the master abandons one. */
    post(4, WRITE);
    run(FRCX_NEXT, nack);
    assert(f->rejected == 1 && counter(5) == 1);
    post(4, WRITE);
    post(8, FRCX_SUB_COMMAND);
    post(8, FRCX_HEAD);
    run(FRCX_START, I2C_DONE);
    assert(f->active && f->length == 1);
    post(0, 0);
    assert(!f->active && !f->length && !board.i2c_due[FRCX_PORT]);
    run(FRCX_STOP, nack);
    post(4, READ);
    post(44, FRCX_FIFO + 1);
    run(FRCX_START, nack);
    assert(f->rejected == 3);

    /* A full slot table still answers and counts what it cannot record. */
    for (unsigned i = 0; i < FRCX_SLOTS; i++) {
        assert(ask(0x2000 + i, NULL, 0, reply) == 0);
    }
    assert(f->untracked == 7 && counter(6) == 7);
    record(FRCX_SLOTS - 1, 0x2000 + FRCX_SLOTS - 8, 0, 0, 1);
    assert(ask(FRCX_BOOT_STATUS, NULL, 0, reply) == 1 && reply[0] == FRCX_BOOT_OVER);
    record(0, FRCX_BOOT_STATUS, 0, 0, 2);

    /* The converter counts the questions, whatever time passes. */
    for (unsigned i = 1; i < 6; ++i) {
        assert(ask(FRCX_WATCHDOG, NULL, 0, reply) == 1 && reply[0] == i);
        now += 1000000000;
    }
    assert(f->watchdog_queries == 5 && sx7_get(board.video, FRCX_ACTIVITY + 12, 4) == 5);
    uint32_t accepted = f->frames;
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_ECHO, NULL, 0));
    assert(f->frames == accepted && !status());

    /* Of a long reply that nobody read, one FIFO stays before the next. */
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_GET_EDID, NULL, 0));
    write_sub(FRCX_SUB_COMMAND, frame, build(FRCX_BOOT_STATUS, NULL, 0));
    read_sub(FRCX_SUB_REPLY, reply, FRCX_FIFO);
    assert(reply[0] == FRCX_HEAD && reply[1] == (uint8_t)(sequence - 1) && reply[2] == 4 && reply[3] == 1);
    read_sub(FRCX_SUB_REPLY, reply, 5);
    assert(!memcmp(reply, (uint8_t[]){FRCX_HEAD, sequence, 1, 0, FRCX_BOOT_OVER}, 5));
    assert(status() == FRCX_READY && !status());

    /* Converter traffic on the shared port never reaches the amplifier. */
    assert(!board.amp.initialized && !board.amp.active && amp_pop(&board.amp) == 0xff);
    test_amp();
    /* test_amp also addresses the comparison board's absent amplifier.
     * Even malformed commands to an attached device have a responder. */
    assert(sx7_get(board.video, missing + 8, 4) == 1);
    for (unsigned at = I2C_MISSING; at < I2C_MISSING_END; at += 4) {
        if (at < missing || at > missing + 8) {
            assert(!sx7_get(board.video, at, 4));
        }
    }
    video_blank();
    screen_power();
    osd_requests();
    hdmi5();
    edid();
    input_timing();
    backlight();
    strength();
    pictures();
    check_monitor();
    check_picture();
    test_light();
    hidden_input();
    main_timing();
    check_panel_power();
    check_reset();
    hub_input();
    return 0;
}
