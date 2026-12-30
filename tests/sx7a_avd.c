/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Boot, start, doorbell and interrupt words of the three video decoders as
 * the AV core drives them. Also what the decoder process shares between
 * them: frame-store geometry, sample layouts, the de-interlacer and the list
 * of finished frames, and the stream decoder's table of frame stores. The process
 * itself is covered by tests/test_decoder.py, tests/test_hevc.py and
 * tests/test_vp9.py. */
#define _GNU_SOURCE
#include "../hardware/lumo-avd.h"
#include "../hardware/lumo-g2.h"
#include "../hardware/lumo-vdsp.h"
#include "../hardware/avd-frames.h"
#include "../hardware/avd-present.h"
#include "../hardware/avd-stores.h"
#include <assert.h>

static void check_boot(void)
{
    uint32_t words[12] = {0};
    SX7Avd d = {words, 0};
    /* The mailbox means nothing until RUN is set, and must be a page. */
    assert(!avd_write(&d, 0x1d, AVD_MAILBOX, 0x0db00000) && !words[AVD_BASE]);
    assert(!avd_write(&d, 0x1d | AVD_RUN, AVD_MAILBOX, 1) && !words[AVD_BASE]);
    assert(!avd_write(&d, 0x1d | AVD_RUN, AVD_MAILBOX, 0x0db00000));
    assert(words[AVD_BASE] == 0x0db00000 && words[AVD_EPOCH] == 1 && words[AVD_COMMANDS] == 1);
    /* Stop bits after boot do not restart it. */
    avd_write(&d, AVD_RUN, AVD_MAILBOX, 0x0db00000 | 2);
    avd_write(&d, AVD_RUN, AVD_MAILBOX, 0x0dc00000);
    assert(words[AVD_BASE] == 0x0db00000 && words[AVD_EPOCH] == 1);
    /* Setting RUN again is harmless. Clearing it stops the engine once. */
    assert(!avd_write(&d, AVD_RUN, AVD_CONTROL, 0x1f) && words[AVD_EPOCH] == 1);
    assert(avd_write(&d, AVD_RUN, AVD_CONTROL, 0x1d) && !words[AVD_BASE] && words[AVD_EPOCH] == 2);
    avd_stop(&d);
    assert(words[AVD_EPOCH] == 2);
    avd_write(&d, AVD_RUN, AVD_MAILBOX, 0x0db00000);
    assert(words[AVD_BASE] == 0x0db00000 && words[AVD_EPOCH] == 3);
}

static void check_events(void)
{
    uint32_t words[12] = {0};
    SX7Avd d = {words, 0};
    avd_write(&d, AVD_RUN, AVD_DOORBELL, 0x00010101);
    assert(!words[AVD_COMMANDS]);
    avd_write(&d, AVD_RUN, AVD_DOORBELL, 0x5e010101);
    assert(words[AVD_COMMANDS] == 1);
    assert(!avd_pending(&d));
    words[AVD_EVENTS] = 3;
    assert(avd_pending(&d));
    assert(!avd_write(&d, AVD_RUN, AVD_ACK, 1) && avd_pending(&d));
    assert(avd_write(&d, AVD_RUN, AVD_ACK, 0x3e000001) && !avd_pending(&d));
    words[AVD_EVENTS]++;
    assert(avd_pending(&d));
    avd_stop(&d);
    assert(!avd_pending(&d));
    /* The display core and older launchers have no page. */
    SX7Avd none = {0};
    avd_stop(&none);
    assert(!avd_pending(&none) && !avd_write(&none, AVD_RUN, AVD_MAILBOX, 0x0db00000));
}

static void check_clock(void)
{
    _Alignas(uint64_t) uint32_t words[AVD_WORDS] = {0};
    SX7Avd d = {words, 0}, none = {0};
    uint64_t *clock = (uint64_t *)(words + AVD_CLOCK);
    uint64_t *alarm = (uint64_t *)(words + AVD_DEADLINE);
    avd_tick(&none, 0);
    assert(avd_deadline(&none, 0, 100) == 100);
    avd_tick(&d, 0);
    assert(*clock == 1 && !*alarm);
    uint64_t now = UINT32_MAX - 10;
    *alarm = now + 20;
    assert(avd_deadline(&d, now, now + 5) == (int64_t)now + 5);
    assert(avd_deadline(&d, now, now + 30) == (int64_t)now + 20);
    avd_tick(&d, now + 19);
    assert(*clock == now + 20 && !words[AVD_COMMANDS]);
    avd_tick(&d, now + 20);
    avd_tick(&d, now + 50);
    assert(!*alarm && words[AVD_COMMANDS] == 1 && !avd_pending(&d));
    *alarm = now + 45;
    avd_tick(&d, now + 55);
    assert(!*alarm && words[AVD_COMMANDS] == 2);
}

static void check_scan(void)
{
    uint32_t words[AVD_WORDS] = {0};
    SX7Avd d = {words, 0};
    struct avd_scan s = {0};
    avd_scan(&d, s);
    assert(!words[AVD_SCAN] && !words[AVD_COMMANDS]);
    s = (struct avd_scan){.luma = 0x18000000, .chroma = 0x18200000};
    avd_scan(&d, s);
    avd_scan(&d, s);
    assert(words[AVD_SCAN] == 2 && words[AVD_COMMANDS] == 1);
    assert(words[AVD_SCAN_LUMA] == 0x18000000 && words[AVD_SCAN_CHROMA] == 0x18200000 && !words[AVD_SCAN_BLANK]);
    s.blank = true;
    avd_scan(&d, s);
    assert(words[AVD_SCAN] == 4 && words[AVD_COMMANDS] == 2 && words[AVD_SCAN_BLANK] == 1);
    /* Every field counts, also when a frame keeps its address. */
    for (unsigned i = 0; i < 4; i++) {
        s = (struct avd_scan){.luma = 0x19000000, .field = i & 1 ? AVD_FIELD_BOTTOM : AVD_FIELD_TOP,
                              .past = {0x18000780, 0x18000000, 0x17000780}};
        avd_scan(&d, s);
        avd_scan(&d, s);
        assert(words[AVD_SCAN] == 6 + 2 * i && words[AVD_SCAN_FIELD] == s.field);
    }
    assert(words[AVD_SCAN_PAST] == 0x18000780 && words[AVD_SCAN_PAST + 2] == 0x17000780);
    s.period = 16666667;
    avd_scan(&d, s);
    avd_scan(&d, s);
    assert(words[AVD_SCAN_PERIOD] == s.period && words[AVD_SCAN] == 14);
    SX7Avd none = {0};
    avd_scan(&none, s);
}

/* The HEVC decoder has no mailbox. The firmware steps its control register
 * through a reset and then lets it run. */
static void check_vdsp(void)
{
    static const uint32_t held[] = {0, 4, 6, 6};
    uint32_t words[VDSP_EVENTS + 1] = {0};
    SX7Vdsp d = {words, 0};
    for (unsigned i = 0; i < 4; i++) {
        assert(vdsp_write(&d, VDSP_CONTROL, held[i]) && !words[VDSP_RUNS] && !words[AVD_COMMANDS]);
    }
    vdsp_write(&d, VDSP_CONTROL, 7);
    vdsp_write(&d, VDSP_CONTROL, 7);
    assert(words[VDSP_RUNS] == 1 && words[AVD_COMMANDS] == 1 && !vdsp_pending(&d));
    words[VDSP_EVENTS] = 2;
    assert(vdsp_pending(&d));
    assert(!vdsp_write(&d, VDSP_ACK, 1) && !vdsp_write(&d, VDSP_ACK + 4, 0) && vdsp_pending(&d));
    assert(vdsp_write(&d, VDSP_ACK, 0) && !vdsp_pending(&d));
    /* A stop withdraws the request. Stop and start both count. */
    words[VDSP_EVENTS]++;
    assert(vdsp_pending(&d) && vdsp_write(&d, VDSP_CONTROL, 6) && !vdsp_pending(&d));
    vdsp_write(&d, VDSP_CONTROL, 7);
    assert(words[VDSP_RUNS] == 3 && words[AVD_COMMANDS] == 3 && !words[AVD_BASE] && !words[AVD_EPOCH]);
    SX7Vdsp none = {0};
    vdsp_write(&none, VDSP_CONTROL, 7);
    vdsp_write(&none, VDSP_ACK, 0);
    assert(!vdsp_pending(&none));
}

/* The VP9 decoder: one start bit, one result and one interrupt a frame. */
static void check_g2(void)
{
    uint32_t words[G2_STATUS + 1] = {0}, state = 0;
    SX7G2 d = {words, &state};
    /* The register image goes over the identity words again and again. */
    for (uint32_t reg = G2_BASE - 8; reg < G2_BASE + G2_BYTES + 8; reg++) {
        uint32_t n = (reg - G2_BASE) / 4;
        assert(g2_fixed(reg) == (reg >= G2_BASE && (n == 0 || n == 50 || n == 54 || n == 56 || n == 60)));
        assert(reg == G2_STATE || !g2_write(&d, reg, 1));
    }
    assert(!words[G2_RUNS] && !g2_pending(&d));

    state = G2_START;
    assert(g2_write(&d, G2_STATE, state) && words[G2_RUNS] == 1 && words[AVD_COMMANDS] == 1);
    assert(!g2_pending(&d) && state == G2_START);
    words[G2_STATUS] = G2_READY | 0x80000003u;
    words[G2_DONE] = 1;
    assert(g2_pending(&d) && state == (G2_RAISED | G2_READY) && words[G2_RUNS] == 2);
    assert(g2_pending(&d) && words[G2_RUNS] == 2);
    /* Acknowledge, then clear the result. Neither is a start or an end. */
    state = G2_READY;
    assert(g2_write(&d, G2_STATE, state) && !g2_pending(&d) && state == G2_READY);
    state = 0;
    assert(g2_write(&d, G2_STATE, state) && !g2_pending(&d) && words[G2_RUNS] == 2 && words[AVD_COMMANDS] == 1);

    /* A masked block finishes without an interrupt. An old result goes. */
    state = G2_START | G2_MASKED | G2_READY;
    g2_write(&d, G2_STATE, state);
    words[G2_STATUS] = G2_ERROR;
    words[G2_DONE] = 3;
    assert(!g2_pending(&d) && state == (G2_MASKED | G2_RAISED | G2_ERROR) && words[G2_RUNS] == 4);

    /* Late answers to frames that were given up or started again. */
    state = G2_START;
    g2_write(&d, G2_STATE, state);
    state = 0;
    assert(g2_write(&d, G2_STATE, state) && words[G2_RUNS] == 6);
    words[G2_DONE] = 5;
    assert(!g2_pending(&d) && !state);
    state = G2_START;
    g2_write(&d, G2_STATE, state);
    g2_write(&d, G2_STATE, state);
    assert(words[G2_RUNS] == 9);
    words[G2_DONE] = 7;
    assert(!g2_pending(&d) && state == G2_START);
    g2_reset(&d);
    assert(!state && words[G2_RUNS] == 10);
    words[G2_DONE] = 9;
    assert(!g2_pending(&d) && !state);
    SX7G2 none = {0};
    g2_reset(&none);
    assert(!g2_pending(&none) && !g2_write(&none, G2_STATE, G2_START));
}

/* Luma of a gray square on a pattern of stripes, at one moment. */
static uint8_t scene(unsigned x, unsigned y, unsigned at)
{
    return x >= at && x < at + 24 && y >= 8 && y < 40 ? 200 : y & 4 ? 60 : 40;
}

/* Four frames whose fields were taken at moment + 0 and + step, eight
 * columns apart from frame to frame. */
static void film_scene(uint8_t *memory, struct picture_source *s, unsigned step)
{
    for (unsigned n = 0; n < 8; n++) {
        s[n] = (struct picture_source){memory + n * 0x4000, memory + n * 0x4000 + 0x2000, AVD_ROWS, 128, 48, 128, 48};
        for (unsigned y = 0; y < 48; y++) {
            for (unsigned x = 0; x < 128; x++) {
                memory[n * 0x4000 + y * 128 + x] = scene(x, y, 8 + 8 * n + (y & 1) * step);
            }
        }
        memset(memory + n * 0x4000 + 0x2000, 128, 0x1000);
    }
}

/* Video keeps still lines and rebuilds moving ones, film is shown whole. */
static void check_fields(void)
{
    static uint8_t memory[8 * 0x4000], luma[128 + 4], chroma[128 + 4];
    struct picture_source s[8];
    for (unsigned film = 0; film < 2; film++) {
        struct fields f = {0};
        film_scene(memory, s, film ? 0 : 4);
        for (unsigned n = 0; n < 8; n++) {
            fields_frame(&f, &s[n], n ? &s[n - 1] : NULL);
            assert(f.whole == (film && 2 * n >= FIELDS_LOCK));
        }
        for (unsigned bottom = 0; bottom < 2; bottom++) {
            f.bottom = bottom;
            for (unsigned i = 0; i < 3; i++) {
                f.past[i] = &s[(14 + bottom - i - 1) / 2]; /* counted in fields */
            }
            for (unsigned y = 10; y < 38; y++) {
                unsigned at = 8 + 8 * 7 + bottom * (film ? 0 : 4);
                fields_rows(&f, &s[7], y, luma, chroma);
                for (unsigned x = 0; x < 128; x++) {
                    /* What the square has just left or reached is built from
                     * its neighbors. Everything else is exact. */
                    bool square = x >= at && x < at + 24, moves = x + 16 >= at && x < at + 32;
                    assert(square ? luma[x] == 200 : moves ? luma[x] >= 40 && luma[x] <= 60 : luma[x] == scene(x, y, at));
                }
                assert(chroma[0] == 128 && chroma[127] == 128);
            }
        }
    }
}

/* What the scan-out engine finds at an address. */
static void check_pictures(void)
{
    static uint8_t memory[1 << 20];
    struct picture_source s, a = {memory, memory + 0x80000, AVD_ROWS, 64, 32, 60, 30};
    assert(!picture_find(memory, &s));
    picture_keep(&a);
    assert(picture_find(memory, &s) && s.luma == memory && s.width == 60 && s.height == 30 && s.pitch == 64);
    assert(picture_find(memory + 64 * 32 - 1, &s) && s.luma == memory && s.width == 60);
    assert(!picture_find(memory + 64 * 32, &s) && !picture_find(a.chroma, &s));
    /* Cropped by eight columns on both sides, but not by an odd number. */
    assert(picture_find(memory + 8, &s) && s.luma == memory + 8 && s.chroma == a.chroma + 8 && s.width == 44);
    assert(picture_find(memory + 7, &s) && s.luma == memory && s.width == 60);
    assert(picture_find(memory + 30, &s) && s.luma == memory && s.width == 60);
    struct picture_source packed = {memory + 0x1000, memory + 0x81000, AVD_PACKED, 80, 32, 64, 32};
    picture_keep(&packed);
    assert(picture_find(memory + 0x1000 + 10, &s) && s.luma == memory + 0x100a && s.width == 48);
    struct picture_source tiles = {memory + 0x2000, memory + 0x82000, AVD_TILES, 64, 32, 64, 32};
    picture_keep(&tiles);
    assert(picture_find(memory + 0x2000 + 8, &s) && s.luma == tiles.luma && s.width == 64);

    /* A frame of another shape replaces all that it touches, in either
     * plane, and nothing else. */
    struct picture_source large = {memory + 64 * 31, memory + 0x90000, AVD_ROWS, 128, 8, 128, 8};
    picture_keep(&large);
    assert(!picture_find(memory, &s) && picture_find(large.luma, &s) && s.width == 128);
    assert(picture_find(packed.luma, &s) && s.width == 64 && picture_find(tiles.luma, &s));
    struct picture_source chroma = {memory + 0xa0000, memory + 0x1000 + 80 * 32 - 1, AVD_ROWS, 16, 16, 16, 16};
    picture_keep(&chroma);
    assert(!picture_find(packed.luma, &s) && picture_find(tiles.luma, &s) && picture_find(chroma.luma, &s));
    struct picture_source other = {memory + 0x82000 + 64 * 16 - 1, memory + 0xb0000, AVD_ROWS, 16, 16, 16, 16};
    picture_keep(&other);
    assert(!picture_find(tiles.luma, &s));
    other = (struct picture_source){memory + 0xb2000, memory + 0xb0000 + 127, AVD_ROWS, 16, 16, 16, 16};
    picture_keep(&other);
    assert(!picture_find(memory + 0x82000 + 64 * 16 - 1, &s) && picture_find(other.luma, &s));

    /* Only the last lines of the new frame reach the old one. */
    picture_keep(&(struct picture_source){other.luma - 16 * 14, memory + 0xc0000, AVD_ROWS, 16, 16, 8, 16});
    assert(picture_find(other.luma, &s) && s.width == 8 && !picture_find(other.luma + 16 * 15, &s));

    /* Frames without a gap leave each other alone. A full list gives up a
     * few old ones for the newest. */
    for (unsigned i = 0; i <= PICTURE_KEPT; i++) {
        uint8_t *at = memory + 384 * (5 * i % (PICTURE_KEPT + 1));
        picture_keep(&(struct picture_source){at, at + 256, AVD_ROWS, 16, 16, 16, 16});
    }
    unsigned known = 0;
    for (unsigned i = 0; i <= PICTURE_KEPT; i++) {
        known += picture_find(memory + 384 * i, &s);
    }
    assert(known >= PICTURE_KEPT - 4 && picture_find(memory + 384 * (PICTURE_KEPT - 4), &s));
}

/* The panel's fault with ten-bit pictures in short rows. */
static void check_torn(void)
{
    static uint8_t memory[3][64], shown[8 * 192 * 4 * 4], whole[sizeof(shown)];
    struct picture_source s = {memory[0], memory[0], AVD_PACKED, TORN_PITCH, 1088, 1920, 1080};
    const struct { uint32_t pitch; enum avd_samples form; uint64_t gap; bool torn; } cases[] = {
        {TORN_PITCH, AVD_PACKED, 16666667, true}, {TORN_PITCH, AVD_PACKED, 33333333, false},
        {6144, AVD_PACKED, 16666667, false}, {TORN_PITCH, AVD_ROWS, 16666667, false},
    };
    for (unsigned c = 0; c < 4; c++) {
        struct picture_rate rate = {0};
        uint64_t now = 5000000000;
        bool torn = false;
        s.pitch = cases[c].pitch;
        s.form = cases[c].form;
        for (unsigned i = 0; i < 60; i++, now += cases[c].gap) {
            s.luma = memory[i % 3];
            torn = picture_torn(&rate, &s, now);
            assert(i || !torn);
            /* The second refresh of one picture is no new picture. */
            assert(picture_torn(&rate, &s, now + 1000) == torn);
        }
        assert(torn == cases[c].torn && !picture_rests(&rate, now));
        /* It is clean again once the clock stands. */
        now += TORN_REST;
        assert(picture_rests(&rate, now) == torn && !picture_torn(&rate, &s, now) && !picture_rests(&rate, now));
    }

    const unsigned width = 192, height = 32;
    for (unsigned i = 0; i < sizeof(whole); i++) {
        whole[i] = i / 4 % width + i / 4 / width;
    }
    memcpy(shown, whole, sizeof(shown));
    picture_tear(shown, width, height);
    assert(!memcmp(shown, whole, width * 4 * height / 8));
    for (unsigned y = height / 8; y < height; y++) {
        assert(memcmp(shown + y * width * 4, whole + y * width * 4, width * 4));
    }
}

static void check_frames(void)
{
    struct avd_layout l;
    assert(!avd_layout(&l, 0, 1088, 16) && !avd_layout(&l, 1928, 1088, 16) && !avd_layout(&l, 1920, 0, 16));
    assert(avd_layout(&l, 1920, 1080, 16) && l.rows == 1088 && l.chroma == 1920 * 1088);
    assert(l.bytes % 2048 == 0 && l.bytes >= l.chroma * 3 / 2 + 2048);
    assert(avd_layout(&l, 1920, 720, 32) && l.rows == 736);

    static uint8_t plane[64 * 16], row[64], back[64];
    memset(plane, 0xee, sizeof(plane));
    for (unsigned i = 0; i < 64; i++) {
        row[i] = i;
    }
    avd_put_row(plane, AVD_TILES, 64, 5, row, 30);
    assert(avd_tile(64, 0, 5) == 64 * 4 + 4 && avd_tile(64, 7, 5) == 64 * 4 + 16 + 4 + 3);
    assert(plane[avd_tile(64, 7, 5)] == 7 && plane[avd_tile(64, 31, 5)] == 31);
    assert(plane[avd_tile(64, 32, 5)] == 0xee && plane[avd_tile(64, 7, 4)] == 0xee && plane[avd_tile(64, 7, 6)] == 0xee);
    avd_get_row(plane, AVD_TILES, 64, 5, back, 32);
    assert(!memcmp(back, row, 32));

    memset(plane, 0xee, sizeof(plane));
    avd_put_row(plane, AVD_ROWS, 64, 3, row, 30);
    assert(!memcmp(plane + 3 * 64, row, 30) && plane[3 * 64 - 1] == 0xee && plane[3 * 64 + 30] == 0xee);
    avd_get_row(plane, AVD_ROWS, 64, 3, back + 32, 30);
    assert(!memcmp(back + 32, row, 30));

    /* Four ten-bit samples in five bytes. Reading keeps the top eight bits. */
    const uint16_t wide[8] = {0x3ff, 0, 0x201, 0x0fc, 1, 2, 4, 0x155};
    const uint8_t packed[10] = {0xff, 0x03, 0x10, 0x20, 0x3f, 0x01, 0x08, 0x40, 0x40, 0x55};
    memset(plane, 0xee, sizeof(plane));
    avd_pack_row(plane, 64, 2, wide, 8);
    assert(!memcmp(plane + 2 * 64, packed, 10) && plane[2 * 64 + 10] == 0xee && plane[2 * 64 - 1] == 0xee);
    avd_get_row(plane, AVD_PACKED, 64, 2, back, 8);
    for (unsigned i = 0; i < 8; i++) {
        assert(back[i] == wide[i] >> 2);
    }
}

/* Release a store as the firmware does, by number and luma address. */
static void give_back(struct stores *t, unsigned store)
{
    stores_release(t, store, stores_luma(t, store));
}

static void check_stores(void)
{
    enum { BASE = 0x48000000, ELSEWHERE = 0x4a000000 };
    static struct stores t;
    struct avd_layout big, small;
    assert(avd_layout(&big, 384, 176, 16) && avd_layout(&small, 384, 144, 16));
    assert(stores_take(&t, 0) == STORES && stores_show(&t, 0) == STORES);
    stores_attach(&t, &big, BASE, 4 * big.bytes + big.bytes / 2);
    assert(t.count == 4);
    for (unsigned i = 0; i < 4; i++) {
        assert(stores_take(&t, 10 + i) == i && stores_luma(&t, i) == BASE + i * big.bytes);
    }
    assert(stores_take(&t, 14) == STORES);
    /* The firmware returns only what it has, by its right name. */
    give_back(&t, 1);
    assert(stores_show(&t, 12) == 2 && stores_show(&t, 12) == STORES && stores_show(&t, 9) == STORES);
    stores_release(&t, 2, stores_luma(&t, 1));
    stores_release(&t, 4, stores_luma(&t, 4));
    stores_release(&t, UINT32_MAX, 0);
    assert(stores_take(&t, 14) == STORES);
    give_back(&t, 2);
    assert(stores_take(&t, 14) == 2 && stores_take(&t, 15) == STORES);

    /* The same memory once more: 0 and 2 lie between frames in use. */
    assert(stores_show(&t, 11) == 1 && stores_show(&t, 13) == 3);
    stores_attach(&t, &big, BASE, 4 * big.bytes);
    assert(stores_show(&t, 10) == STORES);
    assert(stores_take(&t, 20) == 0 && stores_take(&t, 21) == 2 && stores_take(&t, 22) == STORES);
    stores_release(&t, 1, stores_luma(&t, 3));
    stores_release(&t, 3, stores_luma(&t, 1));
    assert(stores_take(&t, 22) == STORES);
    give_back(&t, 1);
    assert(stores_take(&t, 23) == 1 && stores_take(&t, 24) == STORES);
    give_back(&t, 3);
    assert(stores_take(&t, 24) == 3);

    /* Smaller stores: 0 is clear, 1 reaches into old frame 1, 2 into both
     * old frames and 3 into old frame 2. */
    assert(stores_show(&t, 23) == 1 && stores_show(&t, 21) == 2);
    uint32_t old[] = {0, stores_luma(&t, 1), stores_luma(&t, 2)};
    stores_attach(&t, &small, BASE, 4 * big.bytes);
    assert(t.count == 4 && stores_take(&t, 30) == 0 && stores_take(&t, 31) == STORES);
    stores_release(&t, 1, old[1]);
    assert(stores_take(&t, 31) == 1 && stores_take(&t, 32) == STORES);

    /* Two frames with the number 2: the address tells which one is back. */
    stores_attach(&t, &small, ELSEWHERE, 3 * small.bytes);
    for (unsigned i = 0; i < 3; i++) {
        assert(stores_take(&t, 40 + i) == i);
    }
    assert(stores_show(&t, 42) == 2);
    stores_release(&t, 2, old[2]);
    assert(stores_take(&t, 43) == STORES);
    give_back(&t, 2);
    assert(stores_take(&t, 43) == 2);

    /* A flush forgets pictures but no frame. A frame that comes out gives up
     * on pictures from long before. */
    assert(stores_show(&t, 41) == 1);
    stores_cancel(&t);
    assert(stores_take(&t, 100) == 0 && stores_take(&t, 101) == 2 && stores_take(&t, 102) == STORES);
    give_back(&t, 1);
    assert(stores_take(&t, 101 + STORES_PATIENCE) == 1 && stores_show(&t, 101 + STORES_PATIENCE) == 1);
    assert(stores_take(&t, 140) == 0 && stores_take(&t, 141) == STORES);

    /* Both tables have an end. */
    for (unsigned n = 1; n < 5; n++) {
        stores_attach(&t, &small, ELSEWHERE + n * 0x1000000, 100 * small.bytes);
        assert(t.count == STORES);
        for (unsigned i = 0; i < STORES; i++) {
            assert(stores_take(&t, 1000 * n + i) == i && stores_show(&t, 1000 * n + i) == i);
        }
    }
    assert(t.old == STORES_OLD);
}

static void check_avc_size(void)
{
    assert(avd_avc_size(1920, 1088, 0) == AVC_FITS);
    assert(avd_avc_size(1921, 720, 8) == AVC_TOO_WIDE);
    assert(avd_avc_size(1080, 1089, 7) == AVC_REFUSED);
    assert(avd_avc_size(2560, 816, 7) == AVC_FITS);
    assert(avd_avc_size(2561, 816, 7) == AVC_TOO_WIDE);
    assert(avd_avc_size(2560, 817, 7) == AVC_REFUSED);
}

int main(void)
{
    check_avc_size();
    check_boot();
    check_events();
    check_clock();
    check_scan();
    check_fields();
    check_vdsp();
    check_g2();
    check_pictures();
    check_frames();
    check_torn();
    check_stores();
    return 0;
}
