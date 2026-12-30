# SPDX-License-Identifier: GPL-2.0-or-later
"""Read where the display processor places the main video picture.

The stock display firmware turns every picture size choice, overscan and
application window into scaler registers. read() reports the result from
the shared register file as fractions of the source and of the panel, so
sim/desktop.py can draw the source there under the guest's graphics.
unset() tells that nothing has set the scaler up since its reset.
covered() reports the black fill that hides the main video while the
firmware changes inputs, formats or Game Low Latency. Nothing here writes
registers or scales pixels. HDMI 5 does not pass this scaler.

The fields come from comparing orders with registers: 120 orders in ten
HDMI formats, the stock picture sizes, decoded video, and decoded video in
windows that reach beyond the panel, all on the genuine display firmware in
the emulator. The rule in _axis() gives those orders back within 1.7 source
samples. No TV was compared. What the hardware does
with a scaler that nothing set up is not known.
"""

import os
import struct
from typing import NamedTuple

from . import sx7a_timing as timing


# The chip has CROP, STEPS, ZONES and TOTAL twice and uses one bank at a time.
# These are the addresses in the second bank. BANK is on the host's status page:
# 1 or 2, and 0 with an older engine, whose firmware only ever wrote the second.
BANK = 0x6f28
FIRST_BANK = 0x09303000 - 0x09300440
CROP = 0x0930305c     # source columns of one path from bit 13, source lines below
LINES = 0x09560250    # first line, then the line after the last one
COLUMN = 0x095603a4   # first column in the upper half, the scaler's own columns in the lower
COLUMNS = 0x095603ac  # visible columns in the lower half
FIRST_LINE = 16
FIRST_COLUMN = 252
SLACK = 4             # panel pixels lost to the scaler's rounding
PATH = (1920, 1080)   # the largest source that takes one path through the scaler
WIDEST = 3840         # a wider source is reduced to this before the scaler
MARGIN = 16           # columns that each of two paths reads beyond the middle
SPARE = 96            # a narrow decoded picture is taken with less than this many columns more
# The input of the scaler, in the line unit and after it.
INPUT = 0x09600000    # MEMORY, INTERLACED
START = 0x09600014    # first column in the upper half
END = 0x09600018      # column after the last one in the lower half
WIDE_START = 0x09560260  # first column of a source that takes two paths
TAKEN = 0x09601490    # line after the last one, then the columns of one path's input
INTERLACED, MEMORY = 1 << 0, 1 << 2
# Steps in source samples per panel pixel, 16.16, or the inverse where the
# picture gets smaller. The stretch may change along a line: see _bands().
STEPS = 0x09303064
ZONES = 0x09303028    # the seven words after it, and TOTAL, belong to the columns
TOTAL = 0x09303054    # panel columns that the scaler makes, margins included
STEP = 0x1ffff
BANDS = 48            # pieces of a line with an uneven stretch
VIDEO = 0x09560000    # mixer control of the main video
RUNNING, SHOWN = 1 << 31, 1 << 1
FILL = "#000000"      # what hides the video while SHOWN is clear


class Window(NamedTuple):
    """Two rectangles as (left, top, width, height) fractions.

    An uneven stretch also has bands: for each piece of the line its first
    column and width in the source, then on the panel, as fractions of
    these rectangles.
    """

    source: tuple
    panel: tuple
    bands: tuple = ()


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


def _bank(video):
    """What to subtract from an address of the second bank to reach the bank in use."""
    return FIRST_BANK if video is not None and _word(video, BANK) == 1 else 0


def unset(bus, video=None):
    """Whether the scaler still holds the values of its reset.

    The firmware leaves it so until the first request for a picture size.
    """
    return not _word(bus, CROP - _bank(video))


def _axis(first, count, step, shown, size):
    """First sample and number of samples that reach the panel, or None.

    The scaler takes a few more samples for its filter on each side that is
    cut, and sometimes counts one line too few. The step and the size on the
    panel tell what is really shown. An uncut side starts at the edge.
    """
    if not step or first < -SLACK or first + count > size + SLACK:
        return None
    samples = min(shown * step, shown / step, key=lambda n: abs(n - count))
    if abs(samples - count) > max(2 * SLACK, count / 100):
        return None
    before, after = first > 0, first + count < size
    if not before and not after:
        return 0, size
    if before == after:
        start = first + (count - samples) / 2
    else:
        start = size - samples if before else 0
    return start, samples


def _signed(word):
    return word - (1 << 32) if word >> 31 else word


def _bands(zones, total, shown):
    """Pieces of a line whose stretch changes from the edge to the middle.

    Each of three zones has a first step, a slope and a curvature. The two
    latter count in 1 / 2^31. A calculation over whole zones gives the
    source samples that the crop register holds. Returns the samples that
    reach the panel and the bands of a Window, or None for an even stretch.
    """
    if not (zones[3] or zones[4] or zones[9] or zones[10]):
        return None
    middle, last, total = zones[0] >> 16, zones[1] & 0xffff, total & 0xfff
    if not 0 < middle <= last <= total or not 0 < shown <= total:
        return None
    table = ((0, middle, zones[2], zones[3], zones[4]), (middle, last, zones[5], zones[6], zones[7]),
             (last, total, zones[8], zones[9], zones[10]))
    sums = []  # source samples before each zone

    def within(n, step, slope, curve):
        fine = _signed(slope) * n * (n - 1) / 2 + _signed(curve) * n * (n - 1) * (n - 2) / 6
        return n * (step & STEP) / 65536 + fine / (1 << 31)

    for first, end, *steps in table:
        sums.append((sums[-1] if sums else 0) + (within(before[1] - before[0], *before[2:]) if sums else 0))
        before = first, end, *steps

    def sample(column):
        index = 0 if column < middle else 1 if column < last else 2
        return sums[index] + within(column - table[index][0], *table[index][2:])

    left = (total - shown) / 2
    edges = [sample(left + shown * i / BANDS) for i in range(BANDS + 1)]
    whole = edges[-1] - edges[0]
    if whole <= 0 or any(b <= a for a, b in zip(edges, edges[1:])):
        return None
    return whole, tuple(((a - edges[0]) / whole, (b - a) / whole, i / BANDS, 1 / BANDS)
                        for i, (a, b) in enumerate(zip(edges, edges[1:])))


def read(bus, size, video=None):
    """Placement of a source with this (width, height), or None.

    None means that the registers hold no usable window: the scaler is not
    programmed yet, a value is changing, or the window leaves the panel. A
    crop that belongs to an earlier format counts as the whole source.
    """
    def sample():
        bank = _bank(video)
        return tuple(_word(bus, at) for at in (CROP - bank, LINES, COLUMN, COLUMNS, INPUT, START, END, WIDE_START, TAKEN,
                                               STEPS - bank, TOTAL - bank, *range(ZONES - bank, ZONES - bank + 44, 4)))

    mode, words = timing.raster(bus), sample()
    width, height = size
    if mode is None or not width or not height or words != sample():
        return None
    crop, lines, column, columns, source, start, end, wide_start, taken, line_step, total, *zones = words
    x, w = (column >> 16) - FIRST_COLUMN, columns & 0xffff
    y, h = (lines & 0xffff) - FIRST_LINE, (lines >> 16) - (lines & 0xffff)
    if (not crop or x < 0 or y < -1 or w <= 0 or h <= 0 or
            x + w > mode.width + SLACK or y + h > mode.height + SLACK):
        return None
    panel = (x / mode.width, y / mode.height, w / mode.width, h / mode.height)
    # The line unit counts the columns of HDMI from 58 and those of a decoded
    # picture from 56. TAKEN ends a few lines later for HDMI. Its columns are
    # those of the source, or end the first of two paths. A decoded picture of
    # 640 columns is taken with 672, one of 1280 or 1920 with its own.
    memory = source & MEMORY
    width, rows, spare = min(width, WIDEST), crop & 0xfff, 0
    if width > PATH[0]:
        across, first, extra = 2 * ((crop >> 13) - MARGIN), (wide_start & 0xffff) - 20, 0
        expected = width / 2 + 20 + first
    else:
        base, spare = (56, SPARE) if memory else (58, 0)
        first, across = (start >> 16) - base, (end & 0xffff) - (start >> 16)
        extra = 0 if memory else 6 if source & INTERLACED else 2
        expected = width
    # One path fills a panel of 3840 columns two at a time. It then makes half
    # of the visible columns, and its steps along a line are those of a pair.
    made = column & 0xffff
    stretch = _bands(zones, total, made)
    step = stretch[0] / made if stretch else (zones[2] & STEP) / 65536
    seen = _axis(first, across, step, made, width)
    down = _axis((taken >> 16) - rows - extra, rows, (line_step & STEP) / 65536, h, height)
    beyond = (taken & 0xffff) - expected
    if not -2 * SLACK <= beyond <= max(2 * SLACK, spare - 1) or not seen or not down:
        return Window(FULL, panel)
    return Window((seen[0] / width, down[0] / height, seen[1] / width, down[1] / height), panel,
                  stretch[1] if stretch else ())
