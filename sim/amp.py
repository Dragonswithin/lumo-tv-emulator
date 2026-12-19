# SPDX-License-Identifier: GPL-2.0-or-later
"""TAS5707 control port observation."""
import os
import struct
from typing import NamedTuple

# TAS5707 table 12. The demo moves in 1 dB steps. The intervening
# codes between the last gain and master mute are reserved.
LOWEST_GAIN = 0xce
MASTER_MUTE = 0xff
COUNTERS = struct.Struct("<4I4x6I")  # lumo-amp-report.h skips the word at offset 36.


class Transfers(NamedTuple):
    writes: int
    reads: int
    stops: int
    rejected: int
    trims: int
    mute: int
    volume: int
    filters: int
    partial: int
    unsupported: int


def gain(code, fine=0):
    """Requested gain in dB. Master fine volume is in eighth-dB steps."""
    return (48 - code) / 2 + fine / 8


def volume_step(master, up):
    if up:
        return LOWEST_GAIN if master > LOWEST_GAIN else max(0, master - 2)
    return master + 2 if master + 2 <= LOWEST_GAIN else MASTER_MUTE


def meter(master):
    """Give the last valid gain one step on the meter. Zero is silent."""
    end = LOWEST_GAIN + 2
    return round((end - master) * 100 / end) if master <= LOWEST_GAIN else 0


def amplifier_controls(video: int):
    """Sample TAS5707 controls and counters. Neither proves sound is playing."""
    raw = os.pread(video, 8, 0x6520)
    if len(raw) != 8:
        raise ValueError("Short amplifier control read")
    master, ch1, ch2, flags, serial, fine, slew, version = raw
    if not flags & 128:
        return None
    result = dict(master=master, channels=[ch1, ch2], soft_mute=flags & 3,
                  shutdown=bool(flags & 4), blocked=(flags >> 4) & 3,
                  trim="busy" if flags & 8 else "complete" if flags & 64 else "idle")
    if version == 0x80:
        counts = os.pread(video, COUNTERS.size, 20)
        if len(counts) != COUNTERS.size:
            raise ValueError("Short amplifier counter read")
        result.update(serial=serial, fine=fine & 3, slew=slew & 7, transfers=Transfers(*COUNTERS.unpack(counts)))
    return result
