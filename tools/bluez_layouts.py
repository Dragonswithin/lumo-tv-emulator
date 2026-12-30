# SPDX-License-Identifier: GPL-2.0-or-later
"""Fixed, input-only HID over GATT examples. No transport or device access.

Keyboard and mouse maps follow Lumo TV's home/hid_lab.py. The remote and
Series 1914 maps follow sim/le_accessories.py and le_gamepad.py at 05ae92f.
These are synthetic assumptions, not captures or firmware-specific claims.
Keep this data usable without importing the Bumble simulator.
"""

from dataclasses import dataclass
import struct


@dataclass(frozen=True)
class Layout:
    name: str
    appearance: int
    pnp: bytes
    report_map: bytes
    neutral: dict[int, bytes]
    events: tuple[tuple[int, bytes], ...]


# The Report Reference holds the ID. A notification never includes that byte.
_KEYBOARD = bytes.fromhex(
    "05 01 09 06 a1 01 85 01 05 07 19 e0 29 e7 15 00 25 01 75 01 95 08 81 02 "
    "75 08 95 01 81 01 19 00 29 65 15 00 25 65 95 06 81 00 c0"
)
_MOUSE = bytes.fromhex(
    "05 01 09 02 a1 01 85 01 09 01 a1 00 05 09 19 01 29 03 15 00 25 01 75 01 "
    "95 03 81 02 75 05 95 01 81 01 05 01 09 30 09 31 09 38 15 81 25 7f 75 08 "
    "95 03 81 06 c0 c0"
)
# Before the two End Collection items, reserve 16 Constant input bits.
# Only the raw-report checker uses this space. It adds no HID controls.
_STEADY = _MOUSE[:-2] + bytes.fromhex("75 10 95 01 81 01") + _MOUSE[-2:]
_REMOTE = bytes.fromhex(
    "05 0c 09 01 a1 01 85 01 15 00 26 ff 03 19 00 2a ff 03 75 10 95 01 81 00 c0"
)

# Both maps describe the same controls. The alternate swaps stick pairs,
# swaps triggers and places Share ahead of the 15 buttons in the same word.
_PAD = bytes.fromhex("05 01 09 05 a1 01 85 01")
_LEFT = bytes.fromhex("05 01 09 01 a1 00 09 30 09 31 15 00 27 ff ff 00 00 75 10 95 02 81 02 c0")
_RIGHT = bytes.fromhex("05 01 09 01 a1 00 09 32 09 35 15 00 27 ff ff 00 00 75 10 95 02 81 02 c0")
_BRAKE = bytes.fromhex("05 02 09 c5 15 00 26 ff 03 75 0a 95 01 81 02 75 06 95 01 81 03")
_GAS = bytes.fromhex("05 02 09 c4 15 00 26 ff 03 75 0a 95 01 81 02 75 06 95 01 81 03")
_HAT = bytes.fromhex("05 01 09 39 15 01 25 08 35 00 46 3b 01 65 14 75 04 95 01 81 42 65 00 45 00")
_BUTTONS = bytes.fromhex("05 09 19 01 29 0f 15 00 25 01 75 01 95 0f 81 02")
_SHARE = bytes.fromhex("05 0c 09 b2 15 00 25 01 75 01 95 01 81 02")


def _padding(bits):
    return bytes((0x75, bits, 0x95, 1, 0x81, 3))


_CONTROLLER = (_PAD + _LEFT + _RIGHT + _BRAKE + _GAS + _HAT + _padding(4) +
               _BUTTONS + _padding(1) + _SHARE + _padding(7) + b"\xc0")
_ALTERNATE = (_PAD + _RIGHT + _LEFT + _GAS + _BRAKE + _SHARE + _BUTTONS +
              _HAT + _padding(12) + b"\xc0")


def steady_report(index: int) -> bytes:
    """Fifty pixels right, fifty left. The raw index is only a secondary check."""
    if type(index) is not int or not 0 <= index < 5500:
        raise ValueError("Expected a report index from 0 through 5499")
    return struct.pack("<BbbbH", 0, 1 if index % 100 < 50 else -1, 0, 0, index)


def layout(kind: str) -> Layout:
    """Return a fresh layout with a fixed sequence. PnP revision is unknown."""
    if kind in ("keyboard", "passkey", "no-code"):
        vendor, product, appearance = 0x046d, 0xb366, 0x03c1
        mapping = _KEYBOARD
        neutral = {1: bytes(8)}
        # Lowercase l, u, m, o on a US layout. No modifiers or Enter.
        reports = tuple(bytes((0, 0, usage, 0, 0, 0, 0, 0)) for usage in (15, 24, 16, 18))
        if kind == "no-code":
            reports = ()
    elif kind in ("mouse", "plain-mouse", "reordered", "steady"):
        vendor, product, appearance = 0x046d, 0xb034, 0x03c2
        mapping = _MOUSE
        neutral = {1: bytes(4)}
        reports = (struct.pack("<Bbbb", 0, 12, -7, 0), b"\0\0\0\xff", b"\1\0\0\0")
        if kind == "steady":
            mapping = _STEADY
            neutral = {1: bytes(6)}
            reports = ()
        elif kind != "plain-mouse":
            # Separate shortcut keyboard collection, always idle.
            extra = _KEYBOARD.replace(b"\x85\x01", b"\x85\x02", 1)
            if kind == "reordered":
                mapping = extra + mapping
                neutral = {2: bytes(8), 1: bytes(4)}
            else:
                mapping += extra
                neutral[2] = bytes(8)
    elif kind == "remote":
        vendor, product, appearance = 0, 0, 0x0180
        mapping = _REMOTE
        neutral = {1: bytes(2)}
        reports = (b"\xe9\0",)  # Consumer Volume Increment
    elif kind in ("controller", "alternate"):
        vendor, product, appearance = 0x045e, 0x0b13, 0x03c4
        neutral = {1: struct.pack("<4H8x", 32768, 32768, 32768, 32768)}
        if kind == "alternate":
            mapping = _ALTERNATE
            reports = (struct.pack("<7HBx", 0, 65535, 12345, 54321, 1023, 127, 0x2401 << 1 | 1, 7),)
        else:
            mapping = _CONTROLLER
            reports = (struct.pack("<6HBH?", 12345, 54321, 0, 65535, 127, 1023, 7, 0x2401, True),)
    else:
        raise ValueError("Unknown synthetic HID layout")
    events = tuple((1, value) for report in reports for value in (report, neutral[1]))
    pnp = struct.pack("<BHHH", 2, vendor, product, 0)
    return Layout(f"Lumo test {kind}", appearance, pnp, mapping, neutral, events)
