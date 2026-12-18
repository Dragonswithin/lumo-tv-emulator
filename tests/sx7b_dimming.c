/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Run both lighting ports with synthetic buffers. Check every bus access. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static uint8_t bus[0x4000], page[2048], video[20];

static uint8_t *cell(uint8_t *where, uint32_t offset, unsigned size)
{
    if (where == page) {
        assert(size == 1 && offset < sizeof(page));
    } else if (where == video) {
        assert(size == 4 && !(offset & 3) && offset >= 8 && offset <= 16);
    } else {
        assert(where == bus && size == 4 && !(offset & 3));
        assert(offset >= 0x1503c000 && offset < 0x15040000);
        offset -= 0x1503c000;
    }
    return where + offset;
}

static uint32_t sx7_get(uint8_t *where, uint32_t offset, unsigned size)
{
    uint32_t value = 0;
    memcpy(&value, cell(where, offset, size), size);
    return value;
}

static void sx7_put(uint8_t *where, uint32_t offset, unsigned size, uint32_t value)
{
    memcpy(cell(where, offset, size), &value, size);
}

#include "../hardware/lumo-dimming.h"

static SX7Dimming devices[2];

static void prepare(unsigned i, uint32_t len, bool receive)
{
    const uint32_t regs[] = {1, 1, 0, 0, 0, 0, 0x97, 0, 0, 0xa600, 0x107};
    uint32_t source = DIMMER_PAGE + 1024 * i;
    const uint32_t desc[] = {source, 12, 0, 0x86009000 | len, 0x8841, 0, 0, 0,
                             12, source + 512, 0, 0x8902d000 | len, receive ? 0x9001 : 0};
    uint32_t base = i * DIMMER_STRIDE;
    memcpy(&bus[base], regs, sizeof(regs));
    memcpy(&bus[base + DIMMER_TX], desc, sizeof(desc));
    sx7_put(bus, DIMMER_PORT + base + 0x1030, 4, 1);
}

static void start(unsigned i, int64_t now)
{
    dimmer_write(devices, bus, DIMMER_PORT + i * DIMMER_STRIDE + DIMMER_TX + 16, 4, 0x8841, now);
}

int main(void)
{
    memset(page, 0x52, sizeof(page));
    prepare(0, 7, true);
    prepare(1, 512, true);
    start(0, 100);
    start(1, 100);
    assert(devices[0].due == 56100 && devices[1].due == 4096100);
    dimmer_tick(devices, bus, page, 56099);
    assert(page[512] == 0x52 && !devices[0].transfers && sx7_get(bus, DIMMER_PORT + 28, 4) == 16);
    dimmer_tick(devices, bus, page, 56100);
    assert(devices[0].transfers == 1 && devices[0].last_shift == 0x52 && !devices[1].transfers);
    assert(sx7_get(bus, DIMMER_PORT + 28, 4) == 1);
    assert(sx7_get(bus, DIMMER_PORT + 0x110c, 4) == 0x86009000);
    assert(sx7_get(bus, DIMMER_PORT + 0x112c, 4) == 0x8902d000);
    dimmer_tick(devices, bus, page, 4096100);
    for (unsigned i = 0; i < sizeof(page); i++) {
        assert(page[i] == ((i >= 512 && i < 519) || i >= 1536 ? 255 : 0x52));
    }
    memset(page, 0x35, sizeof(page));
    prepare(0, 6, false);
    start(0, 0);
    dimmer_tick(devices, bus, page, 48000);
    assert(devices[0].transfers == 2 && devices[0].last_shift == 0x35);
    for (int size = 0; size <= 513; size += 513) {
        prepare(0, size, true);
        start(0, 0);
        assert(!devices[0].due);
    }
    prepare(0, 7, true);
    start(0, INT64_MAX);
    assert(!devices[0].due);
    start(0, 0);
    start(0, 1);
    sx7_put(bus, DIMMER_PORT + DIMMER_RX + 4, 4, 0x1000);
    dimmer_tick(devices, bus, page, 56100);
    assert(devices[0].transfers == 2 && !devices[0].due && !sx7_get(bus, DIMMER_PORT + 28, 4));
    prepare(0, 8, true);
    start(0, 0);
    dimmer_write(devices, bus, DIMMER_PORT, 4, 0, 42);
    dimmer_tick(devices, bus, page, INT64_MAX);
    for (unsigned i = 0; i < sizeof(page); i++) {
        assert(page[i] == 0x35);
    }
    dimmer_report(devices, video);
    assert(sx7_get(video, 8, 4) == 3 && sx7_get(video, 12, 4) == 525 && sx7_get(video, 16, 4) == 5);
}
