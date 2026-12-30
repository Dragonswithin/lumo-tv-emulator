# SPDX-License-Identifier: GPL-2.0-or-later
"""Input reports for one emulated USB receiver on the board's xHCI port.

Only the board's private video mapping and virtual USB ports are used.
No event devices, host keyboard hooks or text logs.
"""

import math
import os
import struct
import time
from typing import NamedTuple

from . import usb


OFFSET = 0xd2000
MAGIC = 0x424f4c54
HEADER = struct.Struct("<12I")
SLOT = struct.Struct("<BB14s")
SLOTS = 256
MASK = 0xffffffff
KEYBOARD, MOUSE, CONSUMER = range(3)
SHIFT, CTRL = 2, 1


class _Header(NamedTuple):
    magic: int
    configured: int
    mouse_multiplier: int
    leds: int
    reset_count: int
    reserved: int
    heads: tuple
    tails: tuple

    def queued(self, interface):
        return (self.heads[interface] - self.tails[interface]) & MASK

    @property
    def pending(self):
        return sum(self.queued(i) for i in range(3))


# US keyboard page usages. Each entry is a single physical key and its
# modifiers. Return and newline both use Enter.
_ASCII = {" ": (44, 0), "\n": (40, 0), "\r": (40, 0), "\t": (43, 0),
          "\b": (42, 0), "\x1b": (41, 0), "\x7f": (76, 0)}
for _usage, _key in enumerate("abcdefghijklmnopqrstuvwxyz", 4):
    _ASCII[_key] = (_usage, 0)
    _ASCII[_key.upper()] = (_usage, SHIFT)
for _start, _plain, _shifted in ((30, "1234567890", "!@#$%^&*()"), (45, "-=[]\\", "_+{}|"),
                                (51, ";'\x60,./", ':"~<>?')):
    for _usage, (_key, _other) in enumerate(zip(_plain, _shifted, strict=True), _start):
        _ASCII[_key] = (_usage, 0)
        _ASCII[_other] = (_usage, SHIFT)
for _code, _key in enumerate(" abcdefghijklmnopqrstuvwxyz[\\]6-"):
    _ASCII.setdefault(chr(_code), (_ASCII[_key][0], CTRL))


def _integer(value, low, high):
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f"Expected an integer in {low}..{high}")
    return value


def _keycode(key):
    if isinstance(key, str) and key in _ASCII:
        return _ASCII[key]
    if type(key) is int:
        if 4 <= key <= 101:
            return key, 0
        if 0xe0 <= key <= 0xe7:
            return key, 1 << (key - 0xe0)
    raise ValueError("Expected a keyboard usage or one ASCII character")


def _keyboard(held):
    modifiers = 0
    keys = []
    for usage, flags in held.items():
        modifiers |= flags
        if usage < 0xe0:
            keys.append(usage)
    if len(keys) > 6:
        raise ValueError("Boot keyboard accepts up to six non-modifier keys")
    return bytes([modifiers, 0, *keys]).ljust(8, b"\0")


def _write(fd, data, offset):
    if os.pwrite(fd, data, offset) != len(data):
        raise OSError("Short write to the virtual USB receiver")


class Bolt:
    """Single report producer. Use one instance per board."""

    def __init__(self, board):
        self.board = board
        self._reset()

    def _reset(self, generation=None):
        self._generation = generation
        self._keys = {}
        self._buttons = 0
        self._remainder = 0

    def plug(self):
        port = self.board.usb.selected[1]
        if port == usb.BOLT:
            return
        if port != usb.EMPTY:
            raise ValueError("The virtual xHCI port is in use")
        self.board.usb.set_port(1, usb.BOLT)
        self._reset()

    def unplug(self):
        """Removing a held key's receiver sends no release report."""
        if self.board.usb.selected[1] == usb.BOLT:
            self.board.usb.set_port(1, usb.EMPTY)
        self._reset()

    def _header(self):
        if self.board.usb.selected[1] == usb.BOLT:
            raw = os.pread(self.board.video, HEADER.size, OFFSET)
            if len(raw) == HEADER.size:
                words = HEADER.unpack(raw)
                state = _Header(*words[:6], words[6:9], words[9:])
                if state.magic == MAGIC:
                    if any(state.queued(i) > SLOTS for i in range(3)):
                        raise RuntimeError("Invalid virtual USB input queue")
                    if not state.configured or self._generation != state.reset_count:
                        self._reset(state.reset_count)
                    return state
        self._reset()
        return None

    def status(self):
        state = self._header()
        return dict(attached=self.board.usb.selected[1] == usb.BOLT, configured=bool(state and state.configured),
                    pending=state.pending if state else 0, mouse_multiplier=state.mouse_multiplier if state else 0,
                    leds=state.leds if state else 0, reset_count=state.reset_count if state else 0)

    def _ready(self):
        state = self._header()
        if not state or not state.configured:
            raise RuntimeError("The virtual USB receiver is not configured")
        return state

    def _send(self, state, interface, reports):
        """Reserve the entire action before publishing any part of it."""
        if len(reports) > SLOTS - state.queued(interface):
            raise BufferError("Insufficient space in the virtual USB input queue")
        if not reports:
            return
        data = b"".join(SLOT.pack(interface, len(report), report) for report in reports)
        base = OFFSET + HEADER.size + interface * SLOTS * SLOT.size
        head = state.heads[interface]
        start = head % SLOTS * SLOT.size
        first = min(len(data), SLOTS * SLOT.size - start)
        _write(self.board.video, data[:first], base + start)
        if first < len(data):
            _write(self.board.video, data[first:], base)
        # The consumer can advance tail during these writes. Only publish
        # head, and leave the other aligned words to QEMU.
        current = self._ready()
        if (current.reset_count, current.heads[interface]) != (state.reset_count, head):
            raise RuntimeError("The virtual USB receiver changed during input")
        _write(self.board.video, struct.pack("<I", (head + len(reports)) & MASK), OFFSET + 24 + 4 * interface)

    def flush(self, timeout=1.0):
        """Wait until QEMU consumes the reports, with a host-time deadline."""
        if type(timeout) not in (float, int) or not math.isfinite(timeout) or timeout < 0:
            raise ValueError("Expected a finite nonnegative timeout")
        deadline = time.monotonic() + timeout
        state = self._ready()
        while state.pending:
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError("The virtual USB receiver still has pending reports")
            time.sleep(min(.002, left))
            current = self._ready()
            if current.reset_count != state.reset_count:
                raise RuntimeError("The virtual USB receiver reset during input")
            state = current

    def _down(self, key, modifiers):
        usage, flags = _keycode(key)
        if usage in self._keys:
            raise ValueError("The key is already held")
        return {**self._keys, usage: flags | _integer(modifiers, 0, 255)}

    def hold(self, key, *, modifiers=0):
        state = self._ready()
        held = self._down(key, modifiers)
        self._send(state, KEYBOARD, [_keyboard(held)])
        self._keys = held

    def release(self, key=None):
        """Release one key and its modifiers, or all keyboard keys."""
        state = self._ready()
        held = {}
        if key is not None:
            usage, _ = _keycode(key)
            if usage not in self._keys:
                raise ValueError("The key is not held")
            held = self._keys.copy()
            del held[usage]
        self._send(state, KEYBOARD, [_keyboard(held)])
        self._keys = held

    def press(self, key, *, modifiers=0):
        """Tap one key while keeping other held keys down."""
        state = self._ready()
        self._send(state, KEYBOARD, [_keyboard(self._down(key, modifiers)), _keyboard(self._keys)])

    def type_ascii(self, text):
        """Type a complete batch of up to 128 US-layout ASCII characters."""
        state = self._ready()
        if not isinstance(text, str) or not text.isascii():
            raise ValueError("Expected ASCII text")
        if len(text) * 2 > SLOTS - state.queued(KEYBOARD):
            raise BufferError("Insufficient space in the virtual USB input queue")
        reports = []
        for char in text:
            modifiers = SHIFT if state.leds & 2 and char.isalpha() else 0
            usage, flags = _keycode(char)
            reports.extend((_keyboard(self._down(usage, flags ^ modifiers)), _keyboard(self._keys)))
        self._send(state, KEYBOARD, reports)

    type = type_ascii

    def consumer(self, usage):
        state = self._ready()
        self._send(state, CONSUMER, [struct.pack("<H", _integer(usage, 1, 1023)), bytes(2)])

    def move(self, dx, dy, *, buttons=None):
        """Five-bit button mask, with back and forward at bits 3 and 4."""
        state = self._ready()
        mask = self._buttons if buttons is None else _integer(buttons, 0, 31)
        report = struct.pack("<Bhhh", mask, _integer(dx, -32768, 32767), _integer(dy, -32768, 32767), 0)
        self._send(state, MOUSE, [report])
        self._buttons = mask

    def scroll(self, units, *, raw=False):
        """Wheel movement in 1/120 detents. Raw mode always sends the given report units."""
        state = self._ready()
        ticks = _integer(units, -32768, 32767)
        if type(raw) is not bool:
            raise ValueError("Expected a boolean raw wheel setting")
        remainder = self._remainder
        if not raw and not state.mouse_multiplier:
            total = ticks + remainder
            ticks = (abs(total) // 120) * (-1 if total < 0 else 1)
            remainder = total - ticks * 120
        if ticks:
            self._send(state, MOUSE, [struct.pack("<Bhhh", self._buttons, 0, 0, ticks)])
        self._remainder = remainder
