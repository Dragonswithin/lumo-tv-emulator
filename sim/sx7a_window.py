# SPDX-License-Identifier: GPL-2.0-or-later
"""Read where the display processor places the main video picture.

The stock display firmware turns every picture size choice, overscan and
application window into scaler registers. read() reports the result from
the shared register file as fractions of the source and of the panel, so
sim/desktop.py can draw the source there under the guest's graphics.
covered() reports the black fill that hides the main video while the
firmware changes inputs, formats or Game Low Latency. Nothing here writes
registers or scales pixels.

The fields were matched to live requests on the M60-D1's own firmware: a
1920 x 1080 trailer at 2814 x 1584 from column 1146 (clipped by the panel
edge) and at 1986 x 1116 from column 1854, the full panel at both panel
timings, and an inset picture one line lower. The two panel offsets are
the values that those runs gave for column and line zero. A 3840 x 2160
video gave 1936 source columns: see _crop(). The registers with the crop's
origin are not known, see _origin().
"""

import os
import struct
from typing import NamedTuple

from . import sx7a_timing as timing


CROP = 0x0930305c     # source columns of one path from bit 13, source lines below
LINES = 0x09560250    # first line, then the line after the last one
COLUMN = 0x095603a4   # first column in the upper half
COLUMNS = 0x095603ac  # visible columns in the lower half
FIRST_LINE = 16
FIRST_COLUMN = 252
SLACK = 4             # panel pixels lost to the scaler's rounding
PATH = (1920, 1080)   # the largest source that takes one path through the scaler
MARGIN = 16           # columns that each of two paths reads beyond the middle
VIDEO = 0x09560000    # mixer control of the main video
RUNNING, SHOWN = 1 << 31, 1 << 1
FILL = "#000000"      # what hides the video while SHOWN is clear


class Window(NamedTuple):
    """Two rectangles as (left, top, width, height) fractions."""

    source: tuple
    panel: tuple


FULL = (0.0, 0.0, 1.0, 1.0)


def _word(bus, offset):
    raw = os.pread(bus, 4, offset)
    return struct.unpack("<I", raw)[0] if len(raw) == 4 else 0


def covered(bus):
    """Whether the firmware hides the main video behind FILL.

    The stock driver calls this a blue screen. It clears one bit of a
    control word that is otherwise in use, and leaves the color at zero. A
    word that nothing programmed yet hides no picture. HDMI 5 takes another
    path, on which the bit stays clear.
    """
    word = _word(bus, VIDEO)
    return bool(word & RUNNING) and not word & SHOWN


def _crop(word, width, height):
    """Source columns and lines that the scaler uses.

    A wide source is split. Each path scales half of every line and also
    reads a margin on the other side of the middle. The crop changes later
    than the source at a new signal. Less than half of a dimension, or more
    than all of it, belongs to an earlier format, and so does a crop for one
    path when the source needs two. The whole source counts until then.
    """
    columns, lines = word >> 13, word & 0xfff
    if width > PATH[0]:
        if columns <= PATH[0] and lines <= PATH[1]:
            return width, height
        columns = 2 * (columns - MARGIN)
    if width / 2 <= columns <= width and height / 2 <= lines <= height:
        return columns, lines
    return width, height


def _origin(removed, start, end, limit):
    """Infer which side lost the cropped samples. A window that touches one
    panel edge was cut there. Otherwise both sides lose the same amount."""
    first, last = start <= SLACK, end >= limit - SLACK
    return removed / 2 if first == last else removed if first else 0


def read(bus, size):
    """Placement of a source with this (width, height), or None.

    None means that the registers hold no usable window: the scaler is not
    programmed yet, a value is changing, or the window leaves the panel.
    """
    def sample():
        return tuple(_word(bus, at) for at in (CROP, LINES, COLUMN, COLUMNS))

    mode, words = timing.raster(bus), sample()
    width, height = size
    if mode is None or not width or not height or words != sample():
        return None
    crop, lines, column, columns = words
    x, w = (column >> 16) - FIRST_COLUMN, columns & 0xffff
    y, h = (lines & 0xffff) - FIRST_LINE, (lines >> 16) - (lines & 0xffff)
    if (x < 0 or y < 0 or w <= 0 or h <= 0 or
            x + w > mode.width + SLACK or y + h > mode.height + SLACK):
        return None
    panel = (x / mode.width, y / mode.height, w / mode.width, h / mode.height)
    used, rows = _crop(crop, width, height)
    return Window((_origin(width - used, x, x + w, mode.width) / width,
                   _origin(height - rows, y, y + h, mode.height) / height,
                   used / width, rows / height), panel)
