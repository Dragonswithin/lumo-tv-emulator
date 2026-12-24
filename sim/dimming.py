# SPDX-License-Identifier: GPL-2.0-or-later
"""Local dimming of the M60-D1's 64 LED zones, worked out from the drawn picture.

The TV's panel converter measures the picture and drives the zones by itself;
the guest only switches this on (`zones` in sim/backlight.py). Panel in
sim/sx7a_widgets.py passes a small copy of its picture to `Dimming.step` and
then lets `Dimming.draw` change its view. Captures and the guest see none of
it. All work happens on the GUI thread.

Known from the converter's program: it measures 24 by 16 segments, follows a
brighter segment slowly and a darker one quickly (HDR at once), lifts the
result to a floor with a slope above 1, smooths it over the neighbours and
averages it into 8 by 8 zones. It then raises the picture's values where the
light is low, so a dimmed zone looks the same until a value would pass the
maximum or the gain reaches its limit.

The constants below are choices of the model, not the converter's tables:
 - The measurement is hardware whose rule is not known. Here it is the
   brightest color value among SAMPLES by SAMPLES averaged cells.
 - FLOOR, SLOPE, GAIN, KEEP, RISE and FALL are round numbers near the
   converter's. Its real gain is a table that corrects a little less in dark
   zones. The rate of its steps is assumed, so the times are too.
 - The light of a zone fades into the next over about one segment. The real
   spread also has a weak, wide tail, which would light dark zones near a
   bright one a little more.
Left out: the treatment of black bars, extra current for HDR peaks, and the
glow of black, since the panel's contrast is not known.
"""

import math

from PySide6.QtCore import Qt
from PySide6.QtGui import QImage, QPainter

from .backlight import GAMMA

COLUMNS, ROWS = 24, 16  # measured segments
WIDE, HIGH = 3, 2  # segments in one zone
SAMPLES = 2
SIZE = COLUMNS * SAMPLES, ROWS * SAMPLES  # of the picture that step() takes
INTERVAL = 50  # milliseconds between steps

FLOOR = .02  # share of light in a black zone
SLOPE = 1.5
KEEP = .7  # a segment's own weight per direction when smoothing
RISE, FALL = .8, .2  # time constants in seconds
GAIN = 3  # largest factor on picture values

LINEAR = [(value / 255) ** GAMMA for value in range(256)]


def blur(grid, keep):
    """Weigh each segment with its two neighbours, in rows and then in columns. Edges repeat."""
    side = (1 - keep) / 2
    for count, step, starts in ((COLUMNS, 1, range(0, COLUMNS * ROWS, COLUMNS)), (ROWS, COLUMNS, range(COLUMNS))):
        result = grid[:]
        for start in starts:
            line = grid[start:start + count * step:step]
            result[start:start + count * step:step] = [
                keep * at + side * (before + after)
                for before, at, after in zip(line[:1] + line, line, line[1:] + line[-1:])]
        grid = result
    return grid


def picture(values):
    """A gray image with one pixel per segment."""
    data = bytes(part for value in values for part in (*[round(255 * min(1, value))] * 3, 255))
    return QImage(data, COLUMNS, ROWS, COLUMNS * 4, QImage.Format_RGB32).copy()


class Dimming:
    def __init__(self):
        self.levels = None  # filtered measurement per segment
        self.zones = [1.0] * 64  # share of light, row by row
        self.limit = self.loss = None  # images for draw()

    def step(self, image, hdr=False):
        """Measure an RGB32 image of SIZE and move the zones. Return True when they have settled."""
        width, height = SIZE
        data = bytes(image.constBits())
        peaks = list(map(max, data[::4], data[1::4], data[2::4]))
        rows = [list(map(max, *(peaks[y * width + x::SAMPLES][:COLUMNS] for x in range(SAMPLES))))
                for y in range(height)]
        target = [LINEAR[max(cell)] for y in range(0, height, SAMPLES) for cell in zip(*rows[y:y + SAMPLES])]
        if hdr or self.levels is None:
            self.levels = target
        else:
            rise, fall = (1 - math.exp(-INTERVAL / 1000 / time) for time in (RISE, FALL))
            self.levels = [new if abs(new - old) < .002 else old + (new - old) * (rise if new > old else fall)
                           for old, new in zip(self.levels, target)]
        light = blur([min(1, FLOOR + SLOPE * level) for level in self.levels], KEEP)
        self.zones = [sum(light[(y * HIGH + j) * COLUMNS + x * WIDE + i] for j in range(HIGH) for i in range(WIDE))
                      / (WIDE * HIGH) for y in range(ROWS // HIGH) for x in range(COLUMNS // WIDE)]
        spread = blur([self.zones[y // HIGH * (COLUMNS // WIDE) + x // WIDE]
                       for y in range(ROWS) for x in range(COLUMNS)], .5)
        values = [light ** (1 / GAMMA) for light in spread]
        self.limit = picture(values) if min(values) < .998 else None
        self.loss = picture([GAIN * value for value in values]) if GAIN * min(values) < .998 else None
        return self.levels == target

    def draw(self, painter, rect):
        """Change the picture in rect to what the zones let through.

        With full correction a value v stays v, up to the most that the
        zone's light can show: min(v, limit). Below 1 / GAIN of the light
        the correction is incomplete and v also shrinks by `loss`.
        """
        painter.save()
        painter.setRenderHint(QPainter.SmoothPixmapTransform)
        for image, mode in ((self.loss, QPainter.CompositionMode_Multiply),
                            (self.limit, QPainter.CompositionMode_Darken)):
            if image is not None:
                painter.setCompositionMode(mode)
                painter.drawImage(rect, image)
        painter.restore()


def reduce(image):
    """Average a picture down to the SIZE that step() takes."""
    return image.scaled(*SIZE, Qt.IgnoreAspectRatio, Qt.SmoothTransformation).convertToFormat(QImage.Format_RGB32)
