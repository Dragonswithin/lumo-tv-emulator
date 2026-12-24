# SPDX-License-Identifier: GPL-2.0-or-later
"""Find an HDMI 1 to 4 picture that the display processor starts too late.

The processor passes these pictures through line units before its scaler:
unit A alone for up to 1,920 columns, A and B for the halves of a wider
source. The firmware tells each unit in which column a line starts. While
the picture blocks work it waits for their delay, 314 columns for a
progressive signal. With Game Low Latency it does not wait.

A 4:4:4 picture bypasses the blocks. The stock firmware still waits for
them once Game Low Latency is off, so each unit shows its line 314 columns
too late. The end of that line then holds what follows the picture: the
last sample that the unit took, zero samples, which are green, and the
start of the next line. A real M60-D1 shows the same bars on HDMI 4.
HDMI 5 has no such units.

read() takes the line and its lateness from the shared register file.
pieces() turns them into rectangles, which `Panel.draw_source` in
sim/sx7a_widgets.py fills. `Window.late_source` in sim/desktop.py calls
both, for HDMI 1 to 4 only. Nothing here writes registers. ROWS, ZERO and
the held samples are not in registers. They were measured in photos of the
TV. A line that starts too early occurs only while the firmware changes
formats, and is not drawn. docs/HARDWARE.md, "Green bars without Game Low
Latency", compares the result with the TV.
"""

import os
import struct
from typing import NamedTuple

from .sx7a_window import MARGIN, PATH


UNITS = (0x09600000, 0x09680000)  # unit A, then the unit for the right half
# Mode, first and last column of the input, the line start with the first
# column of the output above it, last column of the output.
WORDS = (0x00, 0x10, 0x14, 0x18)
RASTER = 0x09300008  # columns of a whole line, minus one, in the lower half
# Bit 0: the picture blocks are in use. The firmware sets it in unit A only.
# In unit B it writes no more than the sizes in the same word, so unit A's bit
# counts for both.
BLOCKS = 0x09601840
LOW_LATENCY = 0x40   # mode: do not wait for the picture blocks
FIELD = 0x1fff
SPARE = 4            # columns that a unit takes in addition to its picture
UNDELAYED = 6        # the start that fits a picture without the blocks
ROWS = 7             # lines that such a picture is late as well
ZERO = "#008700"     # zero Y, Cb and Cr through the BT.601 matrix


class Line(NamedTuple):
    """One unit's line. Columns of the source count from its left edge,
    columns of the line from the unit's first picture sample."""

    first: int         # source column of that sample
    left: int          # source columns that the unit has to show
    right: int
    late: int          # line column where it starts instead of the first sample
    picture: int       # line column after the last picture sample
    held: int | None   # source column that fills the rest, or None for black
    zero: int          # line column where zero samples start
    resumed: int       # line column after them, black until the next line
    total: int         # line column where the next line's picture starts


class Piece(NamedTuple):
    """Two rectangles as (left, top, width, height) fractions of the source."""

    source: tuple | None  # None is black
    shown: tuple


def _word(bus, offset):
    raw = os.pread(bus, 4, offset)
    return struct.unpack("<I", raw)[0] if len(raw) == 4 else 0


def read(bus, width):
    """Lines of a source with this many columns. Empty unless one starts late.

    Empty also while a unit is set up for another width or just changing,
    and for 4,096 columns, which the processor crops before the units.
    """
    paths = 2 if width > PATH[0] else 1

    def sample():
        return (_word(bus, RASTER), _word(bus, BLOCKS),
                [[_word(bus, unit + at) for at in WORDS] for unit in UNITS[:paths]])

    before = sample()
    if not width or before != sample():
        return ()
    raster, blocks, units = before
    total, lines = (raster & 0xffff) + 1, []
    # Each of two units also takes a margin on the other side of the middle.
    # A single unit takes its spare columns from the blank sides of the
    # picture. Of two units, A takes them from the source, and B gets the
    # start of a line after the end.
    margin, blank = (MARGIN, 0) if paths == 2 else (0, SPARE // 2)
    share = width // paths + margin
    for index, (mode, taken, start, end) in enumerate(units):
        zeros, first = taken & FIELD, index * (width - share)
        opening, closing = ((start >> 16 & FIELD) - zeros - blank, (end & FIELD) - zeros - blank)
        if ((taken >> 16 & FIELD) - zeros != share + SPARE or zeros + share + SPARE > total
                or not 0 <= opening < closing <= share):
            return ()
        waits = not (mode & LOW_LATENCY or blocks & 1)
        late = max(0, (start & FIELD) - UNDELAYED) if waits else 0
        left, right = first + opening + index * margin, first + closing - (not index) * margin
        picture = share + SPARE if paths == 2 and not index else share
        held = None if paths == 1 else SPARE - 1 if index else picture - 1
        lines.append(Line(first, left, right, late, picture, held, total - blank - zeros, total - blank, total))
    return tuple(lines) if any(line.late for line in lines) else ()


def pieces(lines, width, height):
    """Where parts of the source appear. Every place left out shows ZERO."""
    drawn = []
    for line in lines:
        start = line.left - line.first + line.late
        stop = start + line.right - line.left
        row = ROWS if line.late else 0
        # Line columns, the source column they start with, its step per
        # column of the line, and the source row.
        for begin, end, column, step, y in ((0, line.picture, line.first, 1, row),
                                            (line.picture, line.zero, line.held, 0, row),
                                            (line.resumed, line.total, None, 0, row + 1),
                                            (line.total, line.total + line.picture, line.first, 1, row + 1)):
            a, b, tall = max(begin, start), min(end, stop), (height - y) / height
            if a >= b or tall <= 0:
                continue
            source = None if column is None else (
                (column + step * (a - begin)) / width, y / height, (b - a if step else 1) / width, tall)
            drawn.append(Piece(source, ((line.left + a - start) / width, 0, (b - a) / width, tall)))
    return tuple(drawn)
