# SPDX-License-Identifier: GPL-2.0-or-later
"""Read the LED backlight of the panel and turn it into a shade over the picture.

hardware/lumo-backlight.h computes the brightness from the guest's converter
commands and publishes it in the sx7video page. `read` returns that record,
`lines` words it for the board monitor and `shade` gives the opacity of the
black layer that Panel in sim/sx7a_widgets.py draws over the TV's picture.
`zoned` tells whether the LED zones follow the picture, which sim/dimming.py
works out. Drawing is all that it changes. Captures of the TV's picture stay without it.
"""

import os
import struct
from typing import NamedTuple

from .sx7b_display import FRCX_SCREEN

REPORT = struct.Struct("<I4s9I")
OFFSET = FRCX_SCREEN + 4 + 28 + 44  # after the converter's activity and OSD records
SEEN = 1 << 31
FULL = 4095  # largest duty

# A choice of the model. LED light follows the duty in proportion, while a
# picture's values follow the eye. This exponent of a common display turns one
# into the other. The computer's own screen stands for the backlight at full
# duty, since the TV's light output in nits is not known.
GAMMA = 2.2

SENSOR = {0: "Off", 1: "Low", 2: "Medium", 3: "High"}


class Backlight(NamedTuple):
    level: int | None  # 0 to 100. None until the guest sends it
    sensor_mode: int | None
    sensor: int | None  # last reading that the guest sent
    zones: int | None
    clear_action: int | None
    hdr: bool
    by_sensor: bool  # the sensor decides, not the level
    table: bool  # the guest sent its panel's limits and curves
    duty: int
    light: float  # share of the maximum light, 1 while unknown


def read(video):
    """Return the present state, or None without a complete report."""
    raw = os.pread(video, REPORT.size, OFFSET)
    if len(raw) != REPORT.size:
        return None
    count, layout, *settings, flags, duty, light, end = REPORT.unpack(raw)
    if layout != b"BKL1" or not count or count != end or os.pread(video, 4, OFFSET) != raw[:4]:
        return None
    level, *others = (word & 0xffff if word & SEEN else None for word in settings)
    return Backlight(level, *others, bool(flags & 1), bool(flags & 2), bool(flags & 4), duty,
                     1 if level is None else min(1, light / 65536))


def shade(light):
    """Opacity of black that dims a picture to this share of its light."""
    return 1 - light ** (1 / GAMMA)


def zoned(state):
    """Whether the guest has switched local dimming on. Until it does, all zones are alike."""
    return bool(state.zones)


def lines(state):
    if state is None:
        return ["No request"]
    def word(value, names=None):
        return "—" if value is None else (names or {}).get(value, value)
    known = state.level is not None
    return [f"Level         {word(state.level)}",
            f"Auto mode     {word(state.sensor_mode, SENSOR)}",
            f"Sensor value  {word(state.sensor)}",
            f'Follows       {("Sensor" if state.by_sensor else "Level") if known else "—"}',
            f'Panel table   {"Received" if state.table else "Not sent"}',
            f"LED zones     {word(state.zones, {0: 'Off', 1: 'On'})} · {'8 by 8' if zoned(state) else 'all alike'}",
            f"Clear Action  {word(state.clear_action, {0: 'Off', 1: 'On'})}",
            f'HDR           {"Yes" if state.hdr else "No"}',
            f"Duty          {f'{state.duty / FULL:.1%}' if known else '—'}",
            f"Light         {f'{state.light:.1%}' if known else '—'}"]
