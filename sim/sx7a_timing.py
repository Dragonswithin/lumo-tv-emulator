# SPDX-License-Identifier: GPL-2.0-or-later
"""Read host observations of the SX7A mixer, ARM interrupt path and panel."""

from dataclasses import dataclass, replace
import os
import struct


# These little-endian counters are separate from guest register space.
# lumo-blend.h, lumo-panel.h and lumo-mixer-irq.h maintain the three groups.
OFFSET = 0x6200
REPORT = struct.Struct("<53I")
INTERVAL = struct.Struct("<10I4s")
STAMP_OFFSET = 44 * 4  # start of first mask and unmask timestamps
RECEIVERS_AT = 0x6b00
RECEIVERS = struct.Struct("<4s11I")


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

    @property
    def first_flip_while_masked(self):
        """Only report the first measured disable interval, with a 1 ms clock."""
        irq = self.irq
        return bool(irq.disables and irq.disabled_pulses and irq.disable_ms < self.first_ms
                    and (self.first_ms < irq.resume_ms or
                         (not irq.resume_ms and not irq.enabled and irq.disables == 1)))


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


def read(video):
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
            interval = MaskInterval(*counts, elapsed, _receivers(video, irq.disabled_pulses))
    return Report(*values[:4], values[4:12], values[12:20], *values[20:24],
                  Panel(*values[24:31]), irq, interval)
