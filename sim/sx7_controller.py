# SPDX-License-Identifier: GPL-2.0-or-later
"""Host bridge to the virtual C52."""
import os
import select
import struct
import time
from typing import NamedTuple

from .media import writable_path
from . import profile as p

SLOT = 64 * 1024
# Native endian, fixed-width fields from hardware/lumo-link.h. The 64 KiB
# program starts immediately after the control byte and two 16-byte buffers.
HEADER = struct.Struct("=8IB16s16s")
COUNTERS = struct.Struct("=8I")
LINK = "sx7mcu"
# The word-aligned fields that follow the program: lamp, lamp reads, panel writes and keypad.
TRAILER = (HEADER.size + SLOT + 3) & ~3
PANEL = TRAILER + 4
KEYPAD = TRAILER + 12
KEY_POWER, KEY_INPUT, KEY_VOLUME_UP, KEY_VOLUME_DOWN = 1, 2, 4, 8
KEY_MASK = KEY_POWER | KEY_INPUT | KEY_VOLUME_UP | KEY_VOLUME_DOWN
POWER = struct.Struct("=II")
POWER_EVENTS = TRAILER + 16
CLOCK_TICKS = (POWER_EVENTS + POWER.size + 7) & ~7
CLOCK_HZ = 138_240_000  # SX7A controller rate in hardware/lumo-clock.h
WATCHDOG_REQUESTS = CLOCK_TICKS + 8
# Four 32-bit words (watchdog count, IR pair and HDMI), then four DDC reports.
HOLD_CLOCK = WATCHDOG_REQUESTS + 16 + 4 * 64
CLOCK_HELD = HOLD_CLOCK + 4
POWER_TRACE_AT = CLOCK_HELD + 4
POWER_TRACE = struct.Struct("=4I4Q")
REQUEST_TRACE = struct.Struct("=3I4x2Q")


class RequestTrace(NamedTuple):
    current: int
    stopped: int
    first_at: int
    first_before_stop: int


class PowerTrace(NamedTuple):
    signal: int
    stopped_at: int
    started_at: int
    watchdog_at: int
    watchdog_before_stop: int
    requests: RequestTrace | None = None

    @property
    def edge(self):
        return ("—", "Supply fell", "Reset asserted", "Supply + reset")[self.signal]


def power_trace(fd, power):
    """C52 ticks, never host or ARM time. Reject in-progress or mismatched samples."""
    size = POWER_TRACE.size + REQUEST_TRACE.size
    raw = os.pread(fd, size, POWER_TRACE_AT)
    if len(raw) < POWER_TRACE.size:
        raise ValueError("Incomplete controller event times")
    seq, signal, stops, starts, *ticks = POWER_TRACE.unpack_from(raw)
    if (not seq or seq & 1 or signal > 3 or (stops, starts) != power
            or os.pread(fd, 4, POWER_TRACE_AT) != raw[:4]):
        return None
    requests = None
    if len(raw) == size:
        layout, *periods = REQUEST_TRACE.unpack_from(raw, POWER_TRACE.size)
        if layout == 1:
            requests = RequestTrace(*periods)
    return PowerTrace(signal, *ticks, requests)


class Activity(NamedTuple):
    released: int
    loaded: int
    instructions: int
    requests: int
    acknowledgements: int
    responses: int
    interrupts: int
    adc_samples: int


def activity(fd: int) -> Activity:
    """Read only the observation words preceding the two mailbox buffers."""
    data = os.pread(fd, COUNTERS.size, 0)
    if len(data) != COUNTERS.size:
        raise ValueError("Incomplete controller counters")
    return Activity(*COUNTERS.unpack(data))


def hold_clock(fd, pause):
    """Wait for the C52 to stop or resume between instruction batches."""
    word = struct.pack("=I", int(pause))
    if os.pwrite(fd, word, HOLD_CLOCK) != len(word):
        raise ValueError("Incomplete controller clock request")
    deadline = time.monotonic() + 1
    while os.pread(fd, len(word), CLOCK_HELD) != word:
        if time.monotonic() >= deadline:
            raise TimeoutError("The C52 did not acknowledge the clock change.")
        select.select([], [], [], 0.001)


def keypad(fd: int, contacts: int):
    """Drive both M60-D1 resistor ladders together. Zero releases every button."""
    if type(contacts) is not int or contacts & ~KEY_MASK:
        raise ValueError("Invalid keypad contacts")
    writable_path(fd, LINK, p.MIB)
    if os.pwrite(fd, struct.pack("=I", contacts), KEYPAD) != 4:
        raise ValueError("Incomplete keypad write")


def power_key(fd: int, held: bool):
    """Single-button operation used by the automated cold start."""
    keypad(fd, KEY_POWER if held else 0)


def power_events(fd: int) -> tuple[int, int]:
    """The 488 controller's counts of main board supply drops and reset releases."""
    data = os.pread(fd, POWER.size, POWER_EVENTS)
    if len(data) != POWER.size:
        raise ValueError("Incomplete controller power counters")
    return POWER.unpack(data)


def clock_ticks(fd: int) -> int:
    """Read the clock of the 488 controller, independent of its instruction count."""
    data = os.pread(fd, 8, CLOCK_TICKS)
    if len(data) != 8:
        raise ValueError("Incomplete controller clock")
    return struct.unpack("=Q", data)[0]


def watchdog_requests(fd: int) -> int:
    """Count 25-second requests delivered to the C52 mailbox. This does not imply acceptance."""
    data = os.pread(fd, 4, WATCHDOG_REQUESTS)
    if len(data) != 4:
        raise ValueError("Incomplete application watchdog counter")
    return struct.unpack("=I", data)[0]


def intel_hex(code: bytes) -> bytes:
    """Encode ROM at zero without changing a single byte of the program."""
    if not 0 < len(code) <= 65536:
        raise ValueError("Expected a nonempty 16-bit address space")
    records = []
    for start in range(0, len(code), 16):
        part = code[start:start + 16]
        record = struct.pack(">BHB", len(part), start, 0) + part
        records.append(":" + (record + bytes([-sum(record) & 255])).hex().upper())
    return ("\n".join(records) + "\n:00000001FF\n").encode("ascii")
