# SPDX-License-Identifier: GPL-2.0-or-later
"""Check which HDMI pictures sim/sx7a_line_start.py finds late, and where.

The register values are those that the stock M60-D1 firmware wrote for each
state in the emulator. The expected places were measured in photos of a
real M60-D1 in the same states. Drawing the result is in
tests/desktop_check.py.
"""

import os
import struct
import unittest
from unittest.mock import patch

from sim import media, sx7a_line_start as line_start

HD, UHD = (1920, 1080), (3840, 2160)
# Mode, input, start and end of units A and B, then two states of the blocks.
A_HD = [0x003804a8, 0x07bc0038, 0x003a0140, 0x830707ba]
A_UHD = [0x003804a8, 0x07cc0038, 0x00380140, 0x830707c8]
B_UHD = [0x00380420, 0x07cc0038, 0x00380140, 0x030007c8]
BYPASSED, IN_USE = 0x07a007a0, 0x06200623


def changed(unit, **words):
    unit = list(unit)
    for name, word in words.items():
        unit[("mode", "taken", "start", "end").index(name)] = word
    return unit


class LineStart(unittest.TestCase):
    def setUp(self):
        self.bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))

    def program(self, *units, blocks=BYPASSED, raster=0x09240897):
        os.pwrite(self.bus, struct.pack("<I", raster), line_start.RASTER)
        os.pwrite(self.bus, struct.pack("<I", blocks), line_start.BLOCKS)
        for unit, words in zip(line_start.UNITS, units):
            for at, word in zip(line_start.WORDS, words, strict=True):
                os.pwrite(self.bus, struct.pack("<I", word), unit + at)

    def places(self, size):
        """Pieces in whole columns and lines of the source."""
        found = line_start.pieces(line_start.read(self.bus, size[0]), *size)
        def whole(part):
            values = [v * size[i % 2] for i, v in enumerate(part)]
            for value in values:
                self.assertAlmostEqual(value, round(value), places=6)
            return tuple(map(round, values))
        return [(piece.source and whole(piece.source), whole(piece.shown)) for piece in found]

    def test_nothing_programmed(self):
        for width in (0, 1920, 3840):
            self.assertEqual(line_start.read(self.bus, width), ())
        self.assertEqual(line_start.pieces((), *HD), ())

    def test_1080p_without_low_latency_in_444(self):
        # The last 34 columns belong to the next line, after two blank ones.
        self.program(A_HD, B_UHD)
        self.assertEqual(self.places(HD), [
            ((314, 7, 1606, 1073), (0, 0, 1606, 1073)),
            (None, (1606, 0, 222, 1073)),
            (None, (1884, 0, 2, 1072)),
            ((0, 8, 34, 1072), (1886, 0, 34, 1072))])

    def test_2160p_splits_into_two_late_halves(self):
        # Unit A holds its last column, 16 + 4 beyond the middle. Unit B
        # holds the fourth column of the picture and resumes 16 before the middle.
        self.program(A_UHD, B_UHD, raster=0x12490897)
        self.assertEqual(self.places(UHD), [
            ((314, 7, 1626, 2153), (0, 0, 1626, 2153)),
            ((1939, 7, 1, 2153), (1626, 0, 204, 2153)),
            ((0, 8, 34, 2152), (1886, 0, 34, 2152)),
            ((2234, 7, 1606, 2153), (1920, 0, 1606, 2153)),
            ((3, 7, 1, 2153), (3526, 0, 208, 2153)),
            ((1904, 8, 50, 2152), (3790, 0, 50, 2152))])

    def test_pictures_that_the_tv_shows_whole(self):
        # The same formats with Game Low Latency, then with the picture blocks.
        low = changed(A_HD, mode=0x003804e8, start=0x003a0006)
        for unit, blocks in ((low, BYPASSED), (A_HD, IN_USE), (low, IN_USE)):
            self.program(unit, B_UHD, blocks=blocks)
            self.assertEqual(line_start.read(self.bus, 1920), ())
        low = changed(A_UHD, mode=0x003804e8, start=0x00380006), changed(B_UHD, mode=0x00380460, start=0x00380006)
        for units, blocks in ((low, BYPASSED), ((A_UHD, B_UHD), IN_USE)):
            self.program(*units, blocks=blocks)
            self.assertEqual(line_start.read(self.bus, 3840), ())

    def test_start_straight_onto_a_4k_input(self):
        # The firmware leaves unit B's flags and its word for the blocks alone.
        self.program(A_UHD, changed(B_UHD, mode=0x00380000), blocks=IN_USE)
        os.pwrite(self.bus, struct.pack("<I", BYPASSED), line_start.UNITS[1] + 0x1840)
        self.assertEqual(line_start.read(self.bus, 3840), ())

    def test_one_late_half(self):
        self.program(changed(A_UHD, start=0x00380006), B_UHD)
        self.assertEqual(self.places(UHD)[:2], [((0, 0, 1920, 2160), (0, 0, 1920, 2160)),
                                                ((2234, 7, 1606, 2153), (1920, 0, 1606, 2153))])

    def test_shorter_and_cropped_lines(self):
        self.program(changed(A_HD, taken=0x053c0038, end=0x8307053a))
        self.assertEqual(self.places((1280, 720)), [((314, 7, 966, 713), (0, 0, 966, 713)),
                                                    (None, (966, 0, 314, 713))])
        # 480p loses 19 columns on each side to overscan.
        self.program(changed(A_HD, taken=0x030c0038, start=0x004d0140, end=0x830702f7))
        self.assertEqual(self.places((720, 480)), [((333, 7, 387, 473), (19, 0, 387, 473)),
                                                   (None, (406, 0, 295, 473))])

    def test_units_of_another_format_do_not_count(self):
        self.program(A_HD, B_UHD)
        for width in (1280, 720, 3840):
            self.assertEqual(line_start.read(self.bus, width), ())
        self.program(A_UHD, B_UHD)
        for width in (1920, 4096):
            self.assertEqual(line_start.read(self.bus, width), ())
        for change in ({"end": 0}, {"start": 0x00100140}, {"end": 0x1fff}):
            self.program(changed(A_HD, **change))
            self.assertEqual(line_start.read(self.bus, 1920), ())
        self.program(A_HD, raster=0x09240700)
        self.assertEqual(line_start.read(self.bus, 1920), ())

    def test_changing_registers_are_refused(self):
        steady, moved = ([0x09240897, BYPASSED, *unit] for unit in (A_HD, changed(A_HD, start=0x003a0006)))
        for second, late in ((steady, True), (moved, False)):
            words = iter(steady + second)
            with patch.object(line_start, "_word", side_effect=lambda *_: next(words)):
                self.assertEqual(bool(line_start.read(self.bus, 1920)), late)


if __name__ == "__main__":
    unittest.main()
