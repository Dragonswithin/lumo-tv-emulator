# SPDX-License-Identifier: GPL-2.0-or-later
"""Read when the board's frames and interrupts happened.

The device models count the frames of the ARM's mixer, its interrupt, the
receivers and the panel in the host-only sx7video file, and note when each
part of a boot first worked. The mixer's frames are those of the picture.
Its menu layer can run on a raster of its own, and then shares only the
interrupt. `read` returns one immutable sample of all this.
Given the register file too, it adds the rasters and the panel clock that
the guest programmed. Reports that a model is just changing, or that an
older engine does not write, are left out. sim/machine.py takes the
samples and sim/board_monitor.py turns them into text.
"""

from dataclasses import dataclass, replace
import os
import struct


# These little-endian counters are separate from guest register space.
# See lumo-blend.h, lumo-panel.h, lumo-mixer-irq.h and lumo-startup.h.
OFFSET = 0x6200
REPORT = struct.Struct("<53I")
INTERVAL = struct.Struct("<10I4s")
STAMP_OFFSET = 44 * 4  # start of first mask and unmask timestamps
PRIVATE_AT = 0x1000  # lumo-timers.h
PRIVATE = struct.Struct("<4I")
HIGH = 1 << 31
RECEIVERS_AT = 0x6b00
RECEIVERS = struct.Struct("<4s11I")
STARTUP_AT = 0x6b40
STARTUP = struct.Struct("<4sIQQ")
STARTUP_LABELS = ("Primary flip", "Full overlay") + tuple(
    f"HDMI {port} {what}" for what in ("lock", "read", "route", "EDID") for port in range(1, 6))

# Host mirror of the four words used by blend_tick at TIMING_BASE + 0x34.
RASTER_AT = 0x09080034
RASTER = struct.Struct("<4I")
PANEL_TIMING_AT = 0x09a00808
PANEL_TIMING = struct.Struct("<2H")
PLL_AT = 0x0500e87b
PLL = struct.Struct("B22xB")  # Display 0x1500e87b and 0x1500e892
RATES_AT = 0x6f18  # BLEND_RATES and PANEL_RATES in lumo-frame-stats.h
RATES = struct.Struct("<4I")  # picture, menu layer, processor A, panel


@dataclass(frozen=True)
class Raster:
    total_x: int
    total_y: int
    width: int
    height: int

    @property
    def active(self):
        return f"{self.width} × {self.height}"

    @property
    def total(self):
        return f"{self.total_x} × {self.total_y}"


def raster(bus):
    """Graphics raster. The display processor has separate panel totals."""
    raw = os.pread(bus, RASTER.size, RASTER_AT)
    if len(raw) == RASTER.size and raw == os.pread(bus, RASTER.size, RASTER_AT):
        mode = Raster(*RASTER.unpack(raw))
        if 0 < mode.width < mode.total_x and 0 < mode.height < mode.total_y:
            return mode
    return None


def _panel_settings(bus):
    """The group 215 software PLL adds one to each timing field. The
    reference clock can switch before the totals. Check each independently."""
    raw = os.pread(bus, PANEL_TIMING.size, PANEL_TIMING_AT)
    pll = os.pread(bus, PLL.size, PLL_AT)
    totals = base = None
    if len(raw) == PANEL_TIMING.size and raw == os.pread(bus, PANEL_TIMING.size, PANEL_TIMING_AT):
        x, y = PANEL_TIMING.unpack(raw)
        if x and y:
            totals = (x + 1, y + 1)
    if len(pll) == PLL.size and pll == os.pread(bus, PLL.size, PLL_AT):
        family, control = PLL.unpack(pll)
        if family & 0x7f == 98:
            base = (594_000_000, 297_000_000, 148_500_000, 148_500_000)[(control >> 3) & 3]
    return totals, base


@dataclass(frozen=True)
class FirstFrame:
    """One serviced mixer edge and the most recent published controller tick."""
    index: int
    phase: int  # relative to the first explicit IRQ mask, before/during/after
    arm_ns: int
    c52_ticks: int

    @property
    def label(self):
        return STARTUP_LABELS[self.index]


@dataclass(frozen=True)
class Interrupt:
    enables: int
    disables: int
    enabled: bool
    rises: int
    masked: int
    pending: int
    edge: int
    untargeted: int
    cpu: tuple[int, ...]
    disable_ms: int
    resume_ms: int
    disabled_pulses: int
    first_ack_ms: int
    resume_ack_ms: int
    resume_subms_ns: int
    ack_subms_ns: int
    rises_to_ack: int
    ack_ready: bool

    @property
    def accepted(self):
        return sum(self.cpu)

    @property
    def unmask_to_ack_ns(self):
        """First re-enable interval only. Older engines have no fractional stamps."""
        if not self.ack_ready:
            return None
        elapsed_ms = (self.resume_ack_ms - self.resume_ms) & 0xffffffff
        return elapsed_ms * 1_000_000 + self.ack_subms_ns - self.resume_subms_ns


@dataclass(frozen=True)
class Panel:
    # The display MIPS starts independently. Do not compare its absolute
    # timestamps with the ARM mixer's timestamps.
    boundaries: int
    skipped: int
    mmio: int
    ms: int
    pending: int
    cleared: int
    capture_mmio: int
    totals: tuple[int, int] | None = None
    pll_base_hz: int | None = None
    # Next programmed periods as sampled on a panel edge. Zero before the
    # first one. A zero processor rate beside a panel rate means that both
    # share the 60 Hz clock.
    processor_millihz: int = 0
    panel_millihz: int = 0


@dataclass(frozen=True)
class MaskInterval:
    """Deltas and receiver snapshots across the first distributor mask."""
    boundaries: int
    skipped: int
    pending: int
    panel_edges: int
    panel_skipped: int
    panel_latched: int
    panel_cleared: int
    before: int
    after: int
    duration_ns: int
    # Per input, IRQ rises with a lock and with a matching timing read.
    receivers: tuple[tuple[int, int], ...] | None = None
    private_acks: tuple[int, ...] = ()


@dataclass(frozen=True)
class Report:
    boundaries: int
    pulses: int
    pending: int
    ms: int
    raised: tuple[int, ...]
    cleared: tuple[int, ...]
    first_ms: int
    skipped: int
    mmio: int
    first_mask: int
    panel: Panel
    irq: Interrupt
    interval: MaskInterval | None = None
    startup: tuple[FirstFrame, ...] = ()
    raster: Raster | None = None
    private_acks: tuple[int, ...] = ()
    # Rates of the mixer's rasters. Zero before the first frame, and for a
    # menu layer that shares the picture's frames.
    picture_millihz: int = 0
    menu_millihz: int = 0

    @property
    def primary(self):
        # Published rows are in slot order. Slot zero can be absent.
        if self.startup and self.startup[0].index == 0:
            return self.startup[0]
        return None

    @property
    def first_flip_while_masked(self):
        """Prefer the distributor state at the flip. Older engines use a 1 ms clock."""
        if self.primary:
            return self.primary.phase == 1
        irq = self.irq
        return bool(irq.disables and irq.disabled_pulses and irq.disable_ms < self.first_ms
                    and (self.first_ms < irq.resume_ms or
                         (not irq.resume_ms and not irq.enabled and irq.disables == 1)))


def _private_acks(video, *, masked=False):
    """Live bit 31 is a pin level. The first mask uses it as a publication flag."""
    at = RECEIVERS_AT + RECEIVERS.size if masked else PRIVATE_AT
    raw = os.pread(video, PRIVATE.size, at)
    if len(raw) != PRIVATE.size:
        return ()
    words = PRIVATE.unpack(raw)
    if masked and not all(n & HIGH for n in words):
        return ()
    return tuple(n & (HIGH - 1) for n in words)


def _rates(video):
    raw = os.pread(video, RATES.size, RATES_AT)
    return RATES.unpack(raw) if len(raw) == RATES.size else (0, 0, 0, 0)


def _receivers(video, pulses):
    raw = os.pread(video, RECEIVERS.size, RECEIVERS_AT)
    if len(raw) != RECEIVERS.size or raw[:4] != b"RXI1":
        return None
    _, total, *counts = RECEIVERS.unpack(raw)
    # HDMI 1–4 share a receiver. HDMI 5 can be locked at the same time.
    result = tuple(zip(counts[:5], counts[5:], strict=True))
    if (total != pulses or sum(counts[:4]) > pulses
            or any(matched > locked or locked > pulses for locked, matched in result)):
        return None
    return result


def _first_frames(video):
    """Each slot is written once per main boot. Skip a torn publication."""
    size = STARTUP.size * len(STARTUP_LABELS)
    raw = os.pread(video, size, STARTUP_AT)
    if len(raw) != size or b"FST1" not in raw:
        return ()
    again = os.pread(video, size, STARTUP_AT)
    frames = []
    for index, row in enumerate(STARTUP.iter_unpack(raw)):
        tag, phase, ns, ticks = row
        at = index * STARTUP.size
        if (tag == b"FST1" and phase <= 2 and len(again) >= at + STARTUP.size
                and STARTUP.unpack_from(again, at) == row):
            frames.append(FirstFrame(index, phase, ns, ticks))
    return tuple(frames)


def read(video, bus=None):
    data = os.pread(video, REPORT.size + INTERVAL.size, OFFSET)
    if len(data) < REPORT.size:
        raise ValueError("Incomplete display timing counters")
    values = REPORT.unpack_from(data)
    irq = Interrupt(*values[32:34], bool(values[34]), *values[35:40],
                    values[40:44], *values[44:52], bool(values[52]))
    # The ARM publishes the mask interval at unmask and the acknowledgment
    # separately. A single pread can cross either publication. Check only the
    # timestamp suffix so unrelated panel and CPU activity cannot hide it.
    published = len(data) == REPORT.size + INTERVAL.size and data[-4:] == b"MSK1"
    stable = True
    if published or irq.ack_ready:
        stamps = data[STAMP_OFFSET:]
        stable = stamps == os.pread(video, len(stamps), OFFSET + STAMP_OFFSET)
        if not stable or not irq.ack_ready:
            # Do not display a partially published millisecond value as if
            # it had come from an older engine with no sub-ms timestamps.
            irq = replace(irq, resume_ack_ms=0, ack_subms_ns=0, rises_to_ack=0, ack_ready=False)
    interval = None
    if published and stable:
        *counts, subms, _ = INTERVAL.unpack_from(data, REPORT.size)
        ms = (irq.resume_ms - irq.disable_ms) & 0xffffffff
        elapsed = ms * 1_000_000 + irq.resume_subms_ns - subms
        if irq.disables and elapsed >= 0:
            interval = MaskInterval(*counts, elapsed, _receivers(video, irq.disabled_pulses),
                                    _private_acks(video, masked=True))
    settings = _panel_settings(bus) if bus is not None else (None, None)
    picture, menu, processor, panel = _rates(video)
    return Report(*values[:4], values[4:12], values[12:20], *values[20:24],
                  Panel(*values[24:31], *settings, processor, panel),
                  irq, interval, _first_frames(video) if stable else (),
                  raster(bus) if bus is not None else None, _private_acks(video) if stable else (),
                  picture, menu)
