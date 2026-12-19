# SPDX-License-Identifier: GPL-2.0-or-later
"""Read host observations of the SX7A mixer, ARM interrupt path and panel."""

from dataclasses import dataclass
import os
import struct


# These 48 little-endian counters are separate from guest register space.
# lumo-blend.h, lumo-panel.h and lumo-mixer-irq.h maintain the three groups.
OFFSET = 0x6200
REPORT = struct.Struct("<48I")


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

    @property
    def accepted(self):
        return sum(self.cpu)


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

    @property
    def first_flip_while_masked(self):
        """Only report the first measured disable interval, with a 1 ms clock."""
        irq = self.irq
        return bool(irq.disables and irq.disabled_pulses and irq.disable_ms < self.first_ms
                    and (self.first_ms < irq.resume_ms or
                         (not irq.resume_ms and not irq.enabled and irq.disables == 1)))


def read(video):
    data = os.pread(video, REPORT.size, OFFSET)
    if len(data) != REPORT.size:
        raise ValueError("Incomplete display timing counters")
    values = REPORT.unpack(data)
    irq = Interrupt(*values[32:34], bool(values[34]), *values[35:40], values[40:44], *values[44:48])
    return Report(*values[:4], values[4:12], values[12:20], *values[20:24], Panel(*values[24:31]), irq)
