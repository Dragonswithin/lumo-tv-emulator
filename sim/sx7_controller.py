# SPDX-License-Identifier: GPL-2.0-or-later
"""The host's side of the virtual standby controller (C52).

The controller's process and the ARM engine share the sx7mcu file, whose
layout is SX7Link in hardware/lumo-link.h. This module reads it by offset:
activity counts, power events with their times, watchdog requests and
pacing. It writes only the button contacts and the request to hold the
clock, and waits for that one's answer. A report that is being changed
reads as None. tests/sx7a_link.c pins the offsets. `intel_hex` wraps the
controller's program for uCsim.
"""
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
CLOCK_HZ = 144_000_000  # SX7A controller rate in hardware/lumo-clock.h
WATCHDOG_REQUESTS = CLOCK_TICKS + 8
# Four 32-bit words (watchdog count, IR pair and HDMI), then four DDC reports.
HOLD_CLOCK = WATCHDOG_REQUESTS + 16 + 4 * 64
CLOCK_HELD = HOLD_CLOCK + 4
POWER_TRACE_AT = CLOCK_HELD + 4
POWER_TRACE = struct.Struct("=4I4Q")
REQUEST_TRACE = struct.Struct("=3I4x2Q")
INTERVAL_TRACE = struct.Struct("=I4x" + "3I4x2Q" * 2)
PACING = struct.Struct("=4I")
DELAY = struct.Struct("=3I4x")


class RequestTrace(NamedTuple):
    current: int
    stopped: int
    first_at: int
    first_before_stop: int


class Intervals(NamedTuple):
    """Watchdog deliveries other than the 25-second application request."""
    count: int
    first_seconds: int
    last_seconds: int
    first_at: int
    last_at: int


class Pacing(NamedTuple):
    """Lateness at the simulated C52 rate. Each main boot has its own peak."""
    lag_ms: int
    peak_ms: int
    stopped_peak_ms: int
    delay_ms: int | None = None
    stopped_delay_ms: int | None = None


class PowerTrace(NamedTuple):
    signal: int
    stopped_at: int
    started_at: int
    watchdog_at: int
    watchdog_before_stop: int
    requests: RequestTrace | None = None
    running_intervals: Intervals | None = None
    stopped_intervals: Intervals | None = None
    pacing: Pacing | None = None

    @property
    def edge(self):
        return ("—", "Supply fell", "Reset asserted", "Supply + reset")[self.signal]

    @property
    def startup_reset(self):
        """A specific observed order. The controller does not report a cause."""
        interval = self.stopped_intervals
        return bool(self.signal & 2 and self.requests and not self.requests.stopped
                    and interval and interval.count and interval.last_seconds == 40
                    and interval.last_at <= self.stopped_at)


def power_trace(fd, power):
    """C52 event ticks and pacing. Reject in-progress or mismatched samples."""
    prefix = POWER_TRACE.size + REQUEST_TRACE.size
    pacing_at = prefix + INTERVAL_TRACE.size
    delay_at = pacing_at + PACING.size
    raw = os.pread(fd, delay_at + DELAY.size, POWER_TRACE_AT)
    if len(raw) < POWER_TRACE.size:
        raise ValueError("Incomplete controller event times")
    seq, signal, stops, starts, *ticks = POWER_TRACE.unpack_from(raw)
    if (not seq or seq & 1 or signal > 3 or (stops, starts) != power
            or os.pread(fd, 4, POWER_TRACE_AT) != raw[:4]):
        return None
    requests = running = stopped = pacing = None
    if len(raw) >= prefix:
        layout, *periods = REQUEST_TRACE.unpack_from(raw, POWER_TRACE.size)
        if layout == 1:
            requests = RequestTrace(*periods)
    if len(raw) >= pacing_at:
        layout, *periods = INTERVAL_TRACE.unpack_from(raw, prefix)
        if layout == 1:
            running = Intervals(*periods[:5])
            stopped = Intervals(*periods[5:])
    if len(raw) >= delay_at:
        layout, lag, peak, old = PACING.unpack_from(raw, pacing_at)
        if layout == 1 and lag <= peak:
            pacing = Pacing(lag, peak, old)
            if len(raw) == delay_at + DELAY.size:
                layout, delay, previous = DELAY.unpack_from(raw, delay_at)
                if layout == 1:
                    pacing = Pacing(lag, peak, old, delay, previous)
    return PowerTrace(signal, *ticks, requests, running, stopped, pacing)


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
