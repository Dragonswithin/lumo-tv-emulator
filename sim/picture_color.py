# SPDX-License-Identifier: GPL-2.0-or-later
"""Picture settings of the panel converter, from the guest's commands to the viewer's picture.

hardware/lumo-picture.h turns the commands into the converter's register values
and publishes them in the sx7video page. `read` returns them, `lines` words
them for the board monitor, and `Colors` recolors a source picture for Panel
in sim/sx7a_widgets.py with lumo_color() from build/bench.so. Menus and other
graphics stay as they are: the settings belong to the picture window of the
converter. That they do not change graphics is inferred.

The register values follow the converter's own curves. How its hardware uses
some of them is not known, and these are choices of the model:
 - An offset or a brightness counts in 1/4095 of the full output.
 - The end of the tint scale turns the colors by TINT degrees, up toward green.
 - The Color Tuner's largest hue moves a color half the way to the next of
   the six. Its largest saturation or brightness adds a full or a half share.
 - Gamma 2.2 leaves the picture alone, as if the computer's screen had it.
 - Between the points of the 11-point white balance the change is linear.

The guest can also name a color format that the source at HDMI 5 does not
have. `color_format` returns both. YCbCr used as RGB gave a purple picture
with intact white on a TV. MISREAD repeats that from one photo: it raises the
color differences by a fixed amount. Other wrong pairs were not seen on a TV
and only appear in the board monitor.
"""

from concurrent.futures import ThreadPoolExecutor
import ctypes as ct
import math
import os
import struct
from typing import NamedTuple

from PySide6.QtGui import QImage

from . import profile
from .sx7a_signals import COLORS
from .sx7b_display import FRCX_SCREEN

AXES, POINTS = ("Red", "Green", "Blue", "Cyan", "Magenta", "Yellow"), 12
AROUND = 0, 5, 1, 3, 2, 4  # these axes in the order of their hue
REPORT = struct.Struct(f"<I4s{14 + 3 * len(AXES) + 4 * POINTS}iI")
OFFSET = FRCX_SCREEN + 4 + 28 + 44 + 44 + 4  # after the converter's panel word, FRCX_PICTURE
ONE = 2048  # register value of a gain of 1
FULL = 4095
TINT = 45
GAMMA = 2.2
MISREAD = 134, -56, 158  # of 255, added to red, green and blue
LUMA = .2126, .7152, .0722  # ITU-R BT.709
THREADS = min(8, max(1, (os.cpu_count() or 1) // 2))


class Settings(NamedTuple):
    """Differences from the neutral register values."""
    contrast: int
    saturation: int
    tint: int
    brightness: tuple
    gain: tuple
    offset: tuple
    gamma: int  # tenths above 2.2
    tuner: tuple  # hue, saturation and brightness for each of AXES
    positions: tuple
    lifts: tuple  # for red, green and blue


NEUTRAL = Settings(0, 0, 0, (0,) * 3, (0,) * 3, (0,) * 3, 0, ((0,) * 3,) * len(AXES), (), ((),) * 3)


class ColorFormat(NamedTuple):
    """0 for none, else 1 more than the index in COLORS of sim/sx7a_signals.py."""
    named: int  # by the guest for the shown source
    own: int  # of the shown source: the one at HDMI 5, or the main chip on its lines

    @property
    def misread(self):
        return self.named == 1 and self.own > 1


def color_format(video):
    raw = os.pread(video, 2, OFFSET + REPORT.size)  # FRCX_NAMED
    return ColorFormat(*raw) if len(raw) == 2 else ColorFormat(0, 0)


def read(video):
    """Return the present settings, or None without a complete report."""
    raw = os.pread(video, REPORT.size, OFFSET)
    if len(raw) != REPORT.size:
        return None
    count, layout, *v, end = REPORT.unpack(raw)
    if layout != b"COL1" or not count or count != end or os.pread(video, 4, OFFSET) != raw[:4]:
        return None
    points, at = v[13], 14 + 3 * len(AXES)
    rows = [tuple(v[i:i + points]) for i in range(at, at + 4 * POINTS, POINTS)]
    return Settings(*v[:3], tuple(v[3:6]), tuple(v[6:9]), tuple(v[9:12]), v[12],
                    tuple(tuple(v[i:i + 3]) for i in range(14, at, 3)), rows[0], tuple(rows[1:]))


def neutral(state):
    """Whether these settings leave every picture as it is."""
    return state is None or not (any(state[:3]) or any(state.brightness + state.gain + state.offset) or state.gamma
                                 or any(map(any, state.tuner + state.lifts)))


def matrix(state):
    """The 3 by 3 factors from color, tint, contrast and white balance gain."""
    share = 1 + state.saturation / 64
    angle = math.radians(-state.tint / 256 * TINT)
    cos, sin = share * math.cos(angle), share * math.sin(angle)
    red, green, blue = LUMA
    to_blue, to_red = 2 * (1 - blue), 2 * (1 - red)
    rows = []
    for color in range(3):
        row = []
        for source in range(3):
            luma = LUMA[source]
            cb, cr = ((source == 2) - luma) / to_blue, ((source == 0) - luma) / to_red
            # A higher setting turns red toward yellow and yellow toward green.
            cb, cr = cos * cb - sin * cr, sin * cb + cos * cr
            part = (to_red * cr, -(blue * to_blue * cb + red * to_red * cr) / green, to_blue * cb)[color]
            row.append(luma + part)
        factor = (1 + state.contrast / ONE) * (1 + state.gain[color] / ONE)
        rows.append([factor * value for value in row])
    return rows


def lift(state, color, at):
    """What the 11-point white balance adds at a level from 0 to 1023."""
    points = list(zip(state.positions, state.lifts[color], strict=True))
    for (left, low), (right, high) in zip(points, points[1:]):
        if left <= at <= right and right > left:
            return low + (high - low) * (at - left) / (right - left)
    return 0


class Table(ct.Structure):
    """SX7Colors in native/color.h."""
    _fields_ = [("matrix", ct.c_int32 * 9), ("offset", ct.c_int32 * 3), ("tuned", ct.c_int32),
                ("tuner", ct.c_int32 * 18), ("curve", ct.c_uint8 * 4096 * 3)]


def table(state, misread=False):
    result = Table(tuned=any(map(any, state.tuner)))
    factors, added = matrix(state), MISREAD if misread else (0, 0, 0)
    result.matrix[:] = [round(value * FULL / 255 * 1024) for row in factors for value in row]
    result.offset[:] = [round((bright * (1 + gain / ONE) + offset + change * FULL / 255) * 1024)
                        for bright, gain, offset, change in
                        zip(state.brightness, state.gain, state.offset, added, strict=True)]
    result.tuner[:] = [part for axis in AROUND for part in
                       (state.tuner[axis][0] // 2, state.tuner[axis][1], state.tuner[axis][2] // 2)]
    power = (GAMMA + state.gamma / 10) / GAMMA
    for color in range(3):
        result.curve[color][:] = [
            round(255 * min(1, max(0, (x / FULL) ** power + lift(state, color, x / 4) / FULL))) for x in range(4096)]
    return result


class Colors:
    """The present settings, ready to apply. Belongs to the GUI thread."""

    def __init__(self, library=None):
        self.state = self.table = None
        self.library = library or profile.PROJECT / "build" / "bench.so"
        self.run = self.pool = None

    def set(self, state, misread=False):
        """Take over new settings. Return whether the picture changes."""
        state = None if neutral(state) and not misread else (state or NEUTRAL, misread)
        if state == self.state:
            return False
        if state and not self.run:
            self.run = ct.CDLL(str(self.library)).lumo_color
            self.run.argtypes, self.run.restype = [ct.c_void_p, ct.c_void_p, ct.c_uint32, ct.c_void_p], None
            self.pool = ThreadPoolExecutor(THREADS)
        self.state, self.table = state, table(*state) if state else None
        return True

    def apply(self, image):
        """Return a recolored copy of an RGB32 image."""
        if not self.table or image.isNull():
            return image
        result = QImage(image.size(), QImage.Format_RGB32)
        width, height = image.width(), image.height()
        views = image.bits(), result.bits()  # kept until the threads are done
        source, target = (ct.addressof(ct.c_char.from_buffer(view)) for view in views)
        step = -(-height // THREADS)
        jobs = [self.pool.submit(self.run, target + 4 * width * y, source + 4 * width * y,
                                 width * min(step, height - y), ct.addressof(self.table))
                for y in range(0, height, step)]
        for job in jobs:
            job.result()
        return result


def format_line(formats):
    """The color format of the shown source, and the one in use if the guest named another."""
    if formats is None or not any(formats):
        return "Color format  —"
    own, named = (COLORS[value - 1] if 1 <= value <= len(COLORS) else "" for value in (formats.own, formats.named))
    if not own:
        return f"Color format  {named} named"
    return f"Color format  {own}" + (f" · used as {named}" if named and named != own else "")


def lines(state):
    if state is None:
        return ["No request"]

    def three(values):
        return " · ".join(f"{value:+}" if value else "0" for value in values)

    def share(value, one):
        return f"{1 + value / one:.0%}"
    result = [f"Contrast      {share(state.contrast, ONE)}",
              f"Brightness    {three(state.brightness)}",
              f"Color         {share(state.saturation, 64)}",
              f"Tint          {-state.tint / 256:+.0%}" if state.tint else "Tint          0%",
              f"White gain    {' · '.join(share(value, ONE) for value in state.gain)}",
              f"White offset  {three(state.offset)}",
              f"Gamma         {GAMMA + state.gamma / 10:.1f}"]
    if any(map(any, state.lifts)):
        result.append("11 points     Changed")
    result += [f"{name:<13} {three(values)}" for name, values in zip(AXES, state.tuner, strict=True) if any(values)]
    return result
