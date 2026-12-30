# SPDX-License-Identifier: GPL-2.0-or-later
"""Original input-only HID fixtures for a Series X|S (1914) style BLE pad.

The lab assumes unsigned X/Y and Z/Rz stick pairs, ten-bit Brake and
Accelerator triggers, a nullable hat and fifteen Button usages. Share uses
Consumer Record. The firmware and report map on a particular pad are unknown.
The reordered map is a deliberate test of hosts that assume fixed offsets.
Neither fixture provides an output report or rumble.

Usage names follow https://usb.org/sites/default/files/hut1_2.pdf
Share behavior is described at https://stackoverflow.com/questions/69184882/
"""

import struct

from hid_lab import Fixture


_GAMEPAD = bytes.fromhex("05 01 09 05 a1 01 85 01")  # application, report ID 1
_HAT = bytes.fromhex("05 01 09 39 15 01 25 08 35 00 46 3b 01 65 14 75 04 95 01 81 42 65 00 45 00")
_BUTTONS = bytes.fromhex("05 09 19 01 29 0f 15 00 25 01 75 01 95 0f 81 02")
_SHARE = bytes.fromhex("05 0c 09 b2 15 00 25 01 75 01 95 01 81 02")


def _stick(x, y):
    # One physical Pointer collection per stick.
    return bytes([5, 1, 9, 1, 0xa1, 0, 9, x, 9, y]) + bytes.fromhex("15 00 27 ff ff 00 00 75 10 95 02 81 02 c0")


def _pad(bits):
    return bytes([0x75, bits, 0x95, 1, 0x81, 3])


def _trigger(usage):
    return bytes([5, 2, 9, usage]) + bytes.fromhex("15 00 26 ff 03 75 0a 95 01 81 02") + _pad(6)


def _map(variant):
    left, right = _stick(0x30, 0x31), _stick(0x32, 0x35)
    brake, accelerator = _trigger(0xc5), _trigger(0xc4)
    if variant:
        # Button 1 starts in the middle of the first byte after the triggers.
        fields = right + left + accelerator + brake + _SHARE + _BUTTONS + _HAT + _pad(12)
    else:
        fields = left + right + brake + accelerator + _HAT + _pad(4) + _BUTTONS + _pad(1) + _SHARE + _pad(7)
    return _GAMEPAD + fields + b"\xc0"


def _check(values, count, maximum):
    if not (isinstance(values, (list, tuple)) and len(values) == count and
            all(type(v) is int and 0 <= v <= maximum for v in values)):
        raise ValueError(f"Expected {count} integers from 0 to {maximum}")


def encode(*, sticks=(32768,) * 4, triggers=(0, 0), hat=0, buttons=0, share=False, variant=False):
    """One GATT input value. Report ID 1 lives in the Report Reference.

    Sticks are LX, LY, RX, RY. Triggers are left, right. Hat 0 is neutral
    and 1 through 8 run clockwise from up. Bit 0 selects Button usage 1.
    Share has its own usage outside the button mask.
    """
    _check(sticks, 4, 65535)
    _check(triggers, 2, 1023)
    _check((hat,), 1, 8)
    _check((buttons,), 1, 0x7fff)
    if type(share) is not bool or type(variant) is not bool:
        raise ValueError("Expected boolean share and variant")
    if variant:
        lx, ly, rx, ry = sticks
        return struct.pack("<7HBx", rx, ry, lx, ly, triggers[1], triggers[0], buttons << 1 | share, hat)
    return struct.pack("<6HBH?", *sticks, *triggers, hat, buttons, share)


def fixture(variant=False):
    """The same two physical states, including a chord and Share, on both maps."""
    neutral = encode(variant=variant)
    held = encode(sticks=(12345, 54321, 0, 65535), triggers=(127, 1023),
                  hat=7, buttons=0x2401, share=True, variant=variant)
    return Fixture("Lab Series pad", _map(variant), neutral, held, "gamepad")
