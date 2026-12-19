# SPDX-License-Identifier: GPL-2.0-or-later
"""Observe virtual HDMI input stages independently of the selected waveform."""

from dataclasses import dataclass
import time

from . import sx7a_cables as cables, sx7a_signals as signals

PLANS = {"quick": "Quick check", "timings": "All timings", "chroma": "Color sampling",
         "formats": "All formats"}
MEASURE_NS = 250_000_000


def cases(port, plan):
    """One candidate per clock family, or every allowed encoding in the chosen set."""
    if type(port) is not int or not 0 <= port < len(signals.SOURCES) or plan not in PLANS:
        raise ValueError("Choose an HDMI port and a signal set.")
    available = signals.SOURCES[port]
    if plan == "formats":
        return tuple(available.values())
    if plan == "chroma":
        codes = (16, 97, 93, 2 if port == 4 else 6)
        return tuple(s for code in codes for s in available.values() if not s.alternate and s.mode.code == code)
    timings = {}
    for signal in available.values():
        timings.setdefault((signal.mode.code, signal.alternate), signal)
    if plan == "quick":
        order = ((16, False), (19, False), (97, False), (5, False), (63, False),
                 (2, False), (16, True), (102, False))
        return tuple(timings[key] for key in order if key in timings)
    return tuple(timings.values())


@dataclass(frozen=True)
class Reading:
    port: int
    signal: signals.Signal
    clock: bool
    sampled: bool
    routed: bool
    rate: float | None
    packet: bool
    sampling: str | None
    offer: str
    released: bool | None = None

    @property
    def failures(self):
        valid = (("unplug", self.released is not False), ("clock", self.clock),
                 ("read", self.sampled), ("route", self.routed),
                 ("timing", self.rate is not None and abs(self.rate - float(self.signal.hz)) < .001),
                 ("AVI" if self.port < 4 else "converter", self.packet),
                 ("detail", self.sampling == self.signal.sampling))
        return tuple(name for name, ok in valid if not ok)


def read(board, port, wire=None, *, released=None):
    if type(port) is not int or not 0 <= port < len(signals.SOURCES):
        raise ValueError("Choose an HDMI port.")
    if wire is None:
        wire = board.cables.status(board.video, board.bus, board.display, board.link)
    signal = signals.SOURCES[port].get(wire["devices"][port])
    if not signal:
        raise ValueError("Select a test pattern for this HDMI port under Ports.")
    routed = (wire.get("active") == port + 1 and not board.standby and not board.screen_off
              and wire.get("route") == ("main" if port < 4 else "converter"))
    report = wire if routed else wire.get("receiver" if port < 4 else "converter", {})
    if not routed and report.get("port") != port + 1:
        report = {}
    timing = report.get("cadence")
    rate = timing["hz"] if timing and timing["ns"] >= MEASURE_NS and timing["observed"] > 1 else None
    if port < 4:
        packet = signal.matches_avi(report.get("avi"))
    else:
        status = wire.get("converter_status") or {}
        packet = bool(status.get("valid") and status.get("status_read"))
    pixels = board.monitor.read(port, signal.word) if routed else None
    return Reading(port, signal,
                   bool(wire.get("clock") and wire["clock"][port]),
                   bool(wire.get("sampled") and wire["sampled"][port]), routed, rate, packet,
                   signals.pattern_sampling(pixels, signal.mode),
                   signal.offer(wire["profiles"][port] if wire.get("profiles") else None), released)


class Sweep:
    """Step the current bench's device clock. Never advance a CPU guest from a test."""

    def __init__(self, board, port, plan):
        if not board.driver:
            raise ValueError("Automatic HDMI checks run only on the hardware bench.")
        if (board.standby or board.screen_off or not board.remote.ready or board.keypad.mask
                or board.remote.queue):
            raise ValueError("Turn on the display and finish any button press before checking HDMI.")
        self.cases = cases(port, plan)
        self.board = board
        self.port = port
        self.old_input = board.port
        self.old_device = board.cables.devices[port]
        self.done = 0

    def _step(self, milliseconds):
        # 5 ms is shorter than the fastest generated vertical interval.
        for _ in range(0, milliseconds, 5):
            self.board.elapsed_ns += 5_000_000
            self.board.advance(self.board.elapsed_ns)

    def _select(self, port):
        if self.board.port == port:
            return
        if not self.board.remote.submit(f"hdmi{port + 1}"):
            raise RuntimeError("The bench remote is busy.")
        for _ in range(40):
            self._step(25)
            if self.board.port == port and not self.board.remote.queue:
                return
        raise RuntimeError("The receiver did not switch to the requested input.")

    def _plug(self, word):
        self.board.cables.connect(self.board.video, cables.packet(self.port, word))

    def _settle(self, port):
        # Wait for hotplug debounce and an independent span of vertical edges.
        # Return the final observation even on timeout, to show the failed stages.
        for _ in range(30):
            self._step(50)
            state = self.board.observe()
            wire = state["sockets"]["cables"]
            if wire.get("active") == port + 1 and wire.get("cadence", {}).get("ns", 0) >= MEASURE_NS:
                break
        return state

    def next(self):
        if self.done >= len(self.cases):
            raise StopIteration
        signal = self.cases[self.done]
        self._select(self.port)
        self._plug(0)
        for _ in range(15):
            self._step(50)
            disconnected = self.board.observe()["sockets"]["cables"]
            released = disconnected["released"][self.port] and disconnected.get("active") != self.port + 1
            if released:
                break
        self._plug(signal.word)
        state = self._settle(self.port)
        result = read(self.board, self.port, state["sockets"]["cables"], released=released)
        self.done += 1
        return result, state

    def restore(self):
        try:
            self._plug(self.old_device)
            self._select(self.old_input)
            if self.board.cables.devices[self.old_input] > 1:
                self._settle(self.old_input)
            else:
                self._step(50)
        finally:
            # Resume ordinary real-time polling at the last virtual instant.
            self.board.started = time.monotonic_ns() - self.board.elapsed_ns
