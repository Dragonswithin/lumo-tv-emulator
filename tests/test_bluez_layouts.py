# SPDX-License-Identifier: GPL-2.0-or-later
"""Fixed GATT values only. No Bluetooth stack or peripherals required."""
import struct
import unittest

from tests.test_le_gamepad import _items, decode
from tools.bluez_layouts import layout, steady_report


class BluezLayouts(unittest.TestCase):
    def test_input_only_maps_and_releases(self):
        for kind in ("keyboard", "passkey", "no-code", "mouse", "plain-mouse",
                     "steady", "remote", "controller", "alternate"):
            with self.subTest(kind=kind):
                case = layout(kind)
                self.assertEqual(case.name, f"Lumo test {kind}")
                self.assertEqual(len(case.pnp), 7)
                sizes = {}
                depth = rid = width = count = 0
                for tag, value in _items(case.report_map):
                    self.assertNotIn(tag, (0x90, 0xb0))  # output, feature
                    if tag == 0xa0:
                        depth += 1
                    elif tag == 0xc0:
                        depth -= 1
                        self.assertGreaterEqual(depth, 0)
                    elif tag == 0x84:
                        rid = value
                    elif tag == 0x74:
                        width = value
                    elif tag == 0x94:
                        count = value
                    elif tag == 0x80:
                        self.assertTrue(depth and rid and width and count)
                        sizes[rid] = sizes.get(rid, 0) + width * count
                self.assertEqual(depth, 0)
                self.assertEqual(sizes, {i: 8 * len(v) for i, v in case.neutral.items()})
                self.assertEqual(bool(case.events), kind not in ("no-code", "steady"))
                self.assertLessEqual(len(case.events), 8)
                for (rid, active), release in zip(case.events[::2], case.events[1::2], strict=True):
                    self.assertEqual(len(active) * 8, sizes[rid])
                    self.assertLessEqual(len(active), 20)
                    self.assertNotEqual(active, case.neutral[rid])
                    self.assertEqual(release, (rid, case.neutral[rid]))

    def test_keyboard_has_no_modifiers_or_enter(self):
        case = layout("keyboard")
        self.assertEqual(case.appearance, 0x03c1)
        self.assertEqual(case.pnp, bytes.fromhex("02 6d 04 66 b3 00 00"))
        self.assertEqual(case.neutral, {1: bytes(8)})
        expected = [(1, struct.pack("2xB5x", 4 + ord(c) - ord("a"))) for c in "lumo"]
        self.assertEqual(list(case.events[::2]), expected)
        self.assertEqual(layout("passkey").events, case.events)
        self.assertEqual(layout("no-code").events, ())
        for kind in ("passkey", "no-code"):
            self.assertEqual(layout(kind).report_map, case.report_map)

    def test_extra_keyboard_is_idle(self):
        mouse, plain = layout("mouse"), layout("plain-mouse")
        self.assertEqual(mouse.appearance, 0x03c2)
        self.assertEqual(mouse.pnp, bytes.fromhex("02 6d 04 34 b0 00 00"))
        self.assertEqual(plain.neutral, {1: bytes(4)})
        self.assertEqual(mouse.neutral, {1: bytes(4), 2: bytes(8)})
        extra = layout("keyboard").report_map.replace(b"\x85\x01", b"\x85\x02")
        self.assertEqual(mouse.report_map, plain.report_map + extra)
        self.assertEqual(plain.events, mouse.events)
        self.assertEqual({rid for rid, _ in mouse.events}, {1})
        self.assertEqual([struct.unpack("<Bbbb", report) for _, report in mouse.events[::2]],
                         [(0, 12, -7, 0), (0, 0, 0, -1), (1, 0, 0, 0)])

    def test_steady_counter_is_constant_padding(self):
        steady, plain = layout("steady"), layout("plain-mouse")
        self.assertEqual((steady.pnp, steady.appearance), (plain.pnp, plain.appearance))
        self.assertEqual(steady.neutral, {1: bytes(6)})
        self.assertEqual(steady.events, ())
        fields = list(_items(plain.report_map))
        fields[-2:-2] = [(0x74, 16), (0x94, 1), (0x80, 1)]
        self.assertEqual(list(_items(steady.report_map)), fields)
        x = 0
        for index in range(5500):
            data = steady_report(index)
            self.assertEqual(data[:4], b"\0\xff\0\0" if index % 100 >= 50 else b"\0\1\0\0")
            x += int.from_bytes(data[1:2], 'little', signed=True)
            if index % 50 == 49:
                self.assertEqual(x, 50 if index % 100 == 49 else 0)
            self.assertEqual(data[4:], index.to_bytes(2, "little"))
        for invalid in (-1, 5500, 1.0, True, None):
            with self.assertRaises(ValueError):
                steady_report(invalid)

    def test_consumer_volume_once(self):
        remote = layout("remote")
        self.assertEqual(remote.appearance, 0x0180)
        self.assertTrue(remote.report_map.startswith(bytes.fromhex("05 0c 09 01 a1 01")))
        self.assertEqual(remote.events, ((1, b"\xe9\0"), (1, bytes(2))))

    def test_both_series_layouts_decode_identically(self):
        self.assertNotEqual(layout("controller").report_map, layout("alternate").report_map)
        for kind in ("controller", "alternate"):
            case = layout(kind)
            self.assertEqual(case.appearance, 0x03c4)
            self.assertEqual(case.pnp, bytes.fromhex("02 5e 04 13 0b 00 00"))
            held, released = [decode(case.report_map, value) for _, value in case.events]
            self.assertEqual(held, dict(sticks=(12345, 54321, 0, 65535), triggers=(127, 1023),
                                        hat=7, buttons=0x2401, share=True))
            self.assertEqual(released, dict(sticks=(32768,) * 4, triggers=(0, 0),
                                            hat=0, buttons=0, share=False))

    def test_no_custom_input_or_shared_state(self):
        with self.assertRaises(ValueError):
            layout("custom")
        layout("mouse").neutral.clear()
        self.assertEqual(layout("mouse").neutral, {1: bytes(4), 2: bytes(8)})
