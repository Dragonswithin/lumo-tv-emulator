/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Pin the SX7 controller link layout that sim/sx7_controller.py reads and
 * writes by offset: the header, the 64 KiB program and the trailing words
 * for the lamp bus, the panel port, the rear buttons and the
 * controller's counts of main board power events. */
#include <assert.h>
#include <stddef.h>
#include "../hardware/lumo-link.h"
#include "../hardware/lumo-ir.h"

static_assert(offsetof(SX7Link, control) == 32, "eight counters lead the link");
static_assert(offsetof(SX7Link, rom) == 65, "the program follows both mailboxes");
static_assert(offsetof(SX7Link, lamp) == 65604, "the trailer is word aligned");
static_assert(offsetof(SX7Link, lamp_reads) == 65608, "panel port reads");
static_assert(offsetof(SX7Link, panel_writes) == 65612, "panel port writes");
static_assert(offsetof(SX7Link, keypad) == 65616, "keypad button contacts");
static_assert(offsetof(SX7Link, power_offs) == 65620, "main board supply switched off");
static_assert(offsetof(SX7Link, releases) == 65624, "main board reset released");
static_assert(offsetof(SX7Link, clock_ticks) == 65632, "C52 cycles including multi-cycle instructions");
static_assert(offsetof(SX7Link, watchdog_requests) == 65640, "TV application watchdog commands");
static_assert(offsetof(SX7Link, ir_request) == 65644, "remote request word");
static_assert(offsetof(SX7Link, ir_complete) == 65648, "end of waveform");
static_assert(sizeof(SX7Link) <= LINK_BYTES, "the link fits its shared file");

static void infrared(void)
{
    SX7Link link = {0};
    SX7Infrared ir = {0};
    uint64_t ticks = 100;
    assert(!sx7_ir_tick(&ir, &link, ticks));
    link.ir_request = 0x1f1;
    assert(!sx7_ir_tick(&ir, &link, ticks));
    static const bool allowed[256] = {
#define SX7_KEY(name, wire, event) [wire] = true,
#include "../hardware/lumo-ir-keys.h"
#undef SX7_KEY
    };
    for (unsigned key = 0; key < 256; key++) {
        assert(sx7_ir_key(key) == allowed[key]);
        if (!allowed[key]) {
            continue;
        }
        link.ir_request = 0x100 | key;
        uint64_t last = 0;
        uint32_t bits = 0;
        for (unsigned edge = 0; edge < 68; edge++) {
            assert(sx7_ir_tick(&ir, &link, ticks));
            assert(ir.low == !(edge & 1));
            assert(!sx7_ir_tick(&ir, &link, ir.due - 1));
            assert(link.ir_complete != link.ir_request);
            if (ir.low) {
                if (edge == 2) {
                    assert(ticks - last == 24 * SX7_IR_UNIT);
                } else if (edge > 2) {
                    unsigned delta = (ticks - last) / SX7_IR_UNIT;
                    assert(delta == 2 || delta == 4);
                    bits |= (uint32_t)(delta == 4) << ((edge - 4) / 2);
                }
                last = ticks;
            } else {
                assert(ticks - last == (edge == 1 ? 16 : 1) * SX7_IR_UNIT);
            }
            ticks = ir.due;
        }
        assert((bits & 0xffff) == 0xfb04 && ((bits >> 16) & 255) == key && (bits >> 24) == 255 - key);
        assert(!sx7_ir_tick(&ir, &link, ticks));
        assert(link.ir_complete == link.ir_request && !ir.low);
        /* No auto-repeat on a held host request. */
        assert(!sx7_ir_tick(&ir, &link, ticks + 500));
        ticks += 1000;
    }
    /* A held key, here Mute for the Screen Off shortcut. The complete frame is
     * followed by NEC repeats, never another data frame or a stuck key. */
    link.ir_request = SX7_IR_HOLD | 0x209u;
    uint64_t start = ticks;
    for (unsigned edge = 0; edge < 68; edge++) {
        assert(sx7_ir_tick(&ir, &link, ticks));
        ticks = ir.due;
    }
    assert(ticks == start + 192 * SX7_IR_UNIT);
    for (unsigned repeat = 0; repeat < 49; repeat++) {
        const unsigned units[] = {16, 4, 1, repeat == 48 ? 300 : 171};
        for (unsigned i = 0; i < 4; ++i) {
            assert(!sx7_ir_tick(&ir, &link, ticks - 1));
            assert(sx7_ir_tick(&ir, &link, ticks));
            assert(ir.low == !(i & 1) && link.ir_complete != link.ir_request);
            assert(ir.due == ticks + units[i] * SX7_IR_UNIT);
            ticks = ir.due;
        }
    }
    assert(!sx7_ir_tick(&ir, &link, ticks));
    assert(link.ir_complete == link.ir_request && !ir.low);
    assert(!sx7_ir_tick(&ir, &link, ticks + 192 * SX7_IR_UNIT));
}

int main(void)
{
    infrared();
    assert(sx7a_keypad_sample(2, 0) == 1023 && sx7a_keypad_sample(3, 0) == 1023);
    for (unsigned keys = 0; keys < 16; ++keys) {
        assert(sx7a_keypad_sample(2, keys) == (keys & 1 ? 0 : keys & 2 ? 250 : 1023));
        assert(sx7a_keypad_sample(3, keys) == (keys & 4 ? 350 : keys & 8 ? 610 : 1023));
        assert(sx7a_keypad_sample(1, keys) == 1023);
    }
    uint8_t packet[16] = {0x11, 8, 0xff, 0x15, 5, 25};
    assert(sx7a_watchdog_command(8, packet));
    assert(!sx7a_watchdog_command(16, packet));
    for (unsigned i = 0; i < 5; i++) {
        packet[i] ^= 1;
        assert(!sx7a_watchdog_command(8, packet));
        packet[i] ^= 1;
    }
    packet[5] = 40;
    assert(sx7a_watchdog_command(8, packet));
    assert(!sx7a_watchdog_command(0, packet));
    return 0;
}
