/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the real 8052 peripheral with an address space restricted to its registers. */
#include <cassert>
#include <cstddef>
#include "../hardware/lumo-lamp.h"

struct Cells {
    uint8_t fields[15] = {};
#ifdef LUMO_SX7A_488
    uint8_t shared[4] = {0, 1, 2, 3};
#endif
    uint8_t get(unsigned addr) const
    {
        assert(addr >= 0xf010 && addr <= 0xf01e);
        return fields[addr - 0xf010];
    }
    void set(unsigned addr, uint8_t byte)
    {
        assert(addr >= 0xf010 && addr <= 0xf01e);
        fields[addr - 0xf010] = byte;
    }
    void request(SX7Link *link, unsigned op, uint32_t port = 0x1500e8b9, unsigned mask = 2)
    {
        for (unsigned i = 0; i < 4; ++i) {
            set(0xf010 + i, port >> (8 * i));
        }
        set(0xf01e, 0xb0 | mask);
        set(0xf01c, 0x58 | op);
#ifdef LUMO_SX7A_488
        lamp_cycle(this, link, shared);
#else
        lamp_cycle(this, link);
#endif
        assert(get(0xf01c) == 0x58);
    }
};

int main()
{
    static_assert(offsetof(SX7Link, rom) == 65, "Do not move the ROM upload");
    SX7Link link = {};
    Cells ram;
#ifdef LUMO_SX7A_488
    static_assert(offsetof(SX7Link, lamp_reads) == 65608, "Counter ABI");
    static_assert(offsetof(SX7Link, panel_writes) == 65612, "Counter ABI");
    for (unsigned lane = 0; lane < 4; lane += 2) {
        uint32_t at = 0x1500e8b8u + lane;
        for (unsigned value = 0; value < 256; ++value) {
            ram.shared[lane] = value;
            ram.request(&link, 2, at, 1u << lane);
            assert(ram.get(0xf01d) == 1 && ram.get(0xf018 + lane) == value);
            ram.set(0xf014 + lane, 255 - value);
            ram.request(&link, 1, at, 1u << lane);
            assert(ram.get(0xf01d) == 1 && ram.shared[lane] == 255 - value);
        }
        for (unsigned mask = 0; mask < 16; ++mask) {
            if (mask != (1u << lane)) {
                ram.request(&link, 2, at, mask);
                assert(!ram.get(0xf01d));
            }
        }
        ram.request(&link, 1, at + 4, 1u << lane);
        assert(!ram.get(0xf01d));
        ram.request(&link, 3, at, 1u << lane);
        assert(!ram.get(0xf01d));
    }
    ram.request(&link, 1);
    assert(!ram.get(0xf01d) && ram.shared[1] == 1 && ram.shared[3] == 3);
    assert(link.lamp_reads == 512 && link.panel_writes == 512 && !link.lamp);
#else
    ram.set(0xf019, 0xee);
    ram.request(&link, 2);
    assert(ram.get(0xf019) == 0 && link.lamp_reads == 1 && ram.get(0xf01d) == 1);
    ram.set(0xf014, 0x27);
    ram.set(0xf016, 0x92);
    for (unsigned i = 0; i < 256; ++i) {
        ram.set(0xf015, i);
        ram.request(&link, 1);
        assert(link.lamp == ((i + 1) << 8 | i));
        assert(ram.get(0xf01d) == 1);
        ram.request(&link, 2);
        assert(ram.get(0xf019) == i && link.lamp_reads == i + 2);
        lamp_cycle(&ram, &link);
        assert(link.lamp_reads == i + 2 && !ram.get(0xf018) && !ram.get(0xf01a));
    }
    ram.set(0xf015, 17);
    uint32_t prior = link.lamp;
    for (unsigned i = 0; i < 32; ++i) {
        ram.request(&link, 1, 0x1500e8b9 ^ (1u << i));
        assert(!ram.get(0xf01d) && link.lamp == prior);
    }
    for (unsigned i = 0; i < 16; ++i) {
        if (i != 2) {
            ram.request(&link, 2, 0x1500e8b9, i);
            assert(!ram.get(0xf01d) && link.lamp_reads == 257);
        }
    }
    for (unsigned i = 3; i <= 7; ++i) {
        ram.request(&link, i);
        assert(!ram.get(0xf01d) && link.lamp == prior);
    }
    link.lamp = UINT32_MAX;
    ram.request(&link, 1);
    assert(link.lamp == 17);
#endif
}
