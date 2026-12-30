# SPDX-License-Identifier: GPL-2.0-or-later
"""Independent HID reader for the input-only gamepad maps used in the lab.

The guest trial supplies the Report Map it read over ATT. This reader knows
the expected controls by usage and derives the bit positions from that map.
It only accepts the subset of HID items needed by these fixtures.
"""

from importlib.util import find_spec
import unittest

AVAILABLE = find_spec("hid_lab") is not None and find_spec("bumble") is not None
if AVAILABLE:
    from sim.le_gamepad import encode, fixture


def _items(mapping):
    pos = 0
    while pos < len(mapping):
        prefix = mapping[pos]
        pos += 1
        end = pos + (0, 1, 2, 4)[prefix & 3]
        if end > len(mapping) or prefix == 0xfe or (end == pos) != (prefix == 0xc0):
            raise ValueError("Invalid HID short item")
        yield prefix & 0xfc, int.from_bytes(mapping[pos:end], "little")
        pos = end


def _inputs(mapping, report):
    bits = int.from_bytes(report, "little")
    depth = offset = page = size = count = identifier = 0
    low = high = first = None
    local, values = [], {}
    for tag, value in _items(mapping):
        if tag == 0x04:
            page = value
        elif tag == 0x08:
            local.append((page, value))
        elif tag == 0x18:
            first = value
        elif tag == 0x28:
            if first is None or not 0 <= value - first < 32:
                raise ValueError("Invalid HID usage range")
            local.extend((page, i) for i in range(first, value + 1))
            first = None
        elif tag == 0x14:
            low = value
        elif tag == 0x24:
            high = value
        elif tag == 0x74:
            size = value
        elif tag == 0x94:
            count = value
        elif tag == 0x84:
            if value != 1 or identifier:
                raise ValueError("Expected one input report with ID 1")
            identifier = value
        elif tag == 0xa0:
            if not depth and (value != 1 or local != [(1, 5)]):
                raise ValueError("Expected a Game Pad application")
            depth += 1
            local.clear()
        elif tag == 0xc0:
            if not depth or local:
                raise ValueError("Unexpected collection end")
            depth -= 1
        elif tag == 0x80:
            if not (depth and identifier and 0 < size <= 16 and 0 < count <= 32
                    and offset + size * count <= len(report) * 8):
                raise ValueError("Invalid HID input bounds")
            if value & 1:  # constant padding
                if bits >> offset & ((1 << (size * count)) - 1):
                    raise ValueError("Nonzero padding")
            else:
                if (value not in (2, 0x42) or len(local) != count or low is None or high is None
                        or not low <= high < 1 << size):
                    raise ValueError("Expected absolute variable inputs")
                for i, usage in enumerate(local):
                    field = bits >> (offset + size * i) & ((1 << size) - 1)
                    null = value & 0x40 and field == 0
                    if usage in values or not (null or low <= field <= high):
                        raise ValueError("Duplicate usage or value outside the logical range")
                    values[usage] = field
            offset += size * count
            local.clear()
        elif tag not in (0x34, 0x44, 0x64):  # physical limits and units
            raise ValueError("Unsupported HID item")
    if depth or local or first is not None or offset != len(report) * 8:
        raise ValueError("Incomplete map or report of wrong length")
    return values


def decode(report_map, report):
    """Decode the GATT value without a leading Report ID."""
    values = _inputs(report_map, report)
    try:
        sticks = tuple(values.pop((1, axis)) for axis in (0x30, 0x31, 0x32, 0x35))
        triggers = (values.pop((2, 0xc5)), values.pop((2, 0xc4)))
        hat = values.pop((1, 0x39))
        buttons = sum(values.pop((9, bit + 1)) << bit for bit in range(15))
        share = bool(values.pop((0x0c, 0xb2)))
    except KeyError as exc:
        raise ValueError("Missing gamepad usage") from exc
    if values:
        raise ValueError("Unexpected gamepad usage")
    return dict(sticks=sticks, triggers=triggers, hat=hat, buttons=buttons, share=share)


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's hid_lab and locked Bumble")
class Gamepad(unittest.TestCase):
    def test_read_both_maps(self):
        pad, other = fixture(), fixture(True)
        self.assertNotEqual(pad.report_map, other.report_map)
        self.assertNotEqual(pad.held, other.held)
        self.assertNotEqual(decode(pad.report_map, other.held), decode(other.report_map, other.held))
        neutral = dict(sticks=(32768,) * 4, triggers=(0, 0), hat=0, buttons=0, share=False)
        held = dict(sticks=(12345, 54321, 0, 65535), triggers=(127, 1023), hat=7, buttons=0x2401, share=True)
        for variant, lab in enumerate((pad, other)):
            self.assertEqual(len(lab.held), 16)
            self.assertEqual(decode(lab.report_map, lab.neutral), neutral)
            self.assertEqual(decode(lab.report_map, lab.held), held)
            for bit in range(15):
                values = dict(sticks=(0, 65535, 123, 456), triggers=(1023, 1),
                              hat=bit % 9, buttons=1 << bit, share=bool(bit % 2))
                report = encode(**values, variant=bool(variant))
                self.assertEqual(decode(lab.report_map, report), values)

    def test_share_and_button_are_independent(self):
        self.assertEqual(encode(share=True), bytes.fromhex("00 80 00 80 00 80 00 80 00 00 00 00 00 00 00 01"))
        self.assertEqual(encode(buttons=1 << 14)[-3:], b"\0\x40\0")

    def test_unsupported_inputs_and_maps(self):
        for invalid in (dict(hat=9), dict(buttons=0x8000), dict(sticks=(1, 2, 3)),
                        dict(sticks=(1, 2, 3, 65536)), dict(triggers=(0, 1024)),
                        dict(triggers=(-1, 0)), dict(share=1)):
            with self.assertRaises(ValueError):
                encode(**invalid)
        pad = fixture()
        for mapping in (pad.report_map[:-1], pad.report_map[:7], pad.report_map.replace(b"\x85\x01", b"\x85\x02")):
            with self.assertRaises(ValueError):
                decode(mapping, pad.held)
        for report in (pad.held[:-1], b"\x01" + pad.held, pad.held[:-1] + b"\x03"):
            with self.assertRaises(ValueError):
                decode(pad.report_map, report)
