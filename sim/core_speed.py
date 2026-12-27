# SPDX-License-Identifier: GPL-2.0-or-later
"""The switch that slows the ARM cores to about the TV's speed.

One word of the host-only status page turns the limit of
hardware/lumo-core-speed.h on and off while the TV runs. The engines see it
within a millisecond. A restart of the main chip clears the page, so
`sim.machine.Machine` keeps the choice and calls `set_limit` again before
the cores start. `read` returns what the cores counted since then, or None
while the limit is off. Reading touches no guest register.

The hardware bench has no ARM cores and thus no such switch.
"""
import os
import struct
from typing import NamedTuple

PAGE = 0xa0000
WORD = struct.Struct("<I")
CORES = struct.Struct("<16Q")
STEP = 4000  # instructions, CORE_STEP
CHOICES = ("full", "tv")


class Counted(NamedTuple):
    instructions: int
    waited_ns: int  # host time that the cores waited for the TV's pace
    late: float     # share of the steps that this computer ran slower than the TV


def check(choice):
    if choice not in CHOICES:
        raise ValueError("Choose full or tv for the speed of the ARM cores")


def set_limit(video, choice):
    check(choice)
    if os.pwrite(video, WORD.pack(choice == "tv"), PAGE) != WORD.size:
        raise ValueError("Could not change the speed of the ARM cores")


def read(video):
    if not WORD.unpack(os.pread(video, WORD.size, PAGE))[0]:
        return None
    cores = CORES.unpack(os.pread(video, CORES.size, PAGE + 8))
    steps, waited, late = (sum(cores[i::4]) for i in range(3))
    return Counted(steps * STEP, waited, late / steps if steps else 0.0)


def describe(counted):
    """Lines for the board monitor, none while the limit is off."""
    if counted is None:
        return []
    return ["ARM speed     About the TV's",
            f"  Counted     {counted.instructions / 1e6:,.0f} million instructions, waited {counted.waited_ns / 1e9:.1f} s",
            f"  Too slow    {counted.late:.0%} of the work took this computer longer than the TV", ""]
