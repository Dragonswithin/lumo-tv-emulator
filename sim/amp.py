# SPDX-License-Identifier: GPL-2.0-or-later
"""TAS5707 control port observation."""
import os

# TAS5707 table 12. The demo moves in 1 dB steps. The intervening
# codes between the last gain and master mute are reserved.
LOWEST_GAIN = 0xce
MASTER_MUTE = 0xff


def volume_step(master, up):
    if up:
        return LOWEST_GAIN if master > LOWEST_GAIN else max(0, master - 2)
    return master + 2 if master + 2 <= LOWEST_GAIN else MASTER_MUTE


def meter(master):
    """Give the last valid gain one step on the meter. Zero is silent."""
    end = LOWEST_GAIN + 2
    return round((end - master) * 100 / end) if master <= LOWEST_GAIN else 0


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
