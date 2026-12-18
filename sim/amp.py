# SPDX-License-Identifier: GPL-2.0-or-later
"""TAS5707 control port observation."""
import os


def amplifier_controls(video: int):
    """One committed TAS5707 snapshot. Channel gates do not prove sound is playing."""
    raw = os.pread(video, 4, 0x6520)
    if len(raw) != 4:
        raise ValueError("Short amplifier control read")
    master, ch1, ch2, flags = raw
    if not flags & 128:
        return None
    return dict(master=master, channels=[ch1, ch2], soft_mute=flags & 3,
                shutdown=bool(flags & 4), blocked=(flags >> 4) & 3,
                trim="busy" if flags & 8 else "complete" if flags & 64 else "idle")
