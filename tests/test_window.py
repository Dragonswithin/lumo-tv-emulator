# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the video window decoder against synthetic scaler registers.

Covers sim/sx7a_window.py: full panel, clipped and inset windows at both
panel timings, sources wide enough for two scaler paths, formats that
change before the crop, the fill over the video, and values that must be
refused. Drawing through the window is in tests/desktop_check.py.
"""

import os
import struct
import unittest
from unittest.mock import patch

from sim import media, sx7a_timing as timing, sx7a_window as window

UHD = (4640, 2200, 3840, 2160)
HD = (2200, 1125, 1920, 1080)


class Scaler(unittest.TestCase):
    def setUp(self):
        self.bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))

    def program(self, x, y, w, h, crop=(1920, 1080), raster=UHD):
        double = raster is UHD
        os.pwrite(self.bus, timing.RASTER.pack(*raster), timing.RASTER_AT)
        for at, word in ((window.CROP, crop[0] << 13 | crop[1]),
                         (window.LINES, (16 + y + h) << 16 | 16 + y),
                         (window.COLUMN, (252 + x) << 16 | w >> double),
                         (window.COLUMNS, double << 18 | w)):
            os.pwrite(self.bus, struct.pack("<I", word), at)

    def check(self, got, source, panel):
        for ours, theirs in zip(got.source + got.panel, source + panel, strict=True):
            self.assertAlmostEqual(ours, theirs, places=6)

    def test_nothing_programmed(self):
        self.assertIsNone(window.read(self.bus, (1920, 1080)))
        os.pwrite(self.bus, timing.RASTER.pack(*UHD), timing.RASTER_AT)
        self.assertIsNone(window.read(self.bus, (1920, 1080)))
        self.program(0, 0, 3840, 2160)
        self.assertIsNone(window.read(self.bus, (0, 0)))

    def test_full_panel_at_both_timings(self):
        for raster in (UHD, HD):
            self.program(0, 0, *raster[2:], raster=raster)
            self.assertEqual(window.read(self.bus, (1920, 1080)), window.Window(window.FULL, window.FULL))

    def test_window_inside_the_panel(self):
        self.program(1000, 200, 1920, 1080)
        self.check(window.read(self.bus, (1920, 1080)), window.FULL,
                   (1000 / 3840, 200 / 2160, .5, .5))

    def test_clipped_window_loses_the_side_beyond_the_edge(self):
        # 2000 columns wide from 2840, and from -1000: half of each remains.
        self.program(2840, 0, 1000, 1000, crop=(960, 1080))
        self.check(window.read(self.bus, (1920, 1080)), (0, 0, .5, 1), (2840 / 3840, 0, 1000 / 3840, 1000 / 2160))
        self.program(0, 0, 1000, 1000, crop=(960, 1080))
        self.check(window.read(self.bus, (1920, 1080)), (.5, 0, .5, 1), (0, 0, 1000 / 3840, 1000 / 2160))
        self.program(400, 1660, 1000, 500, crop=(1920, 540))
        self.check(window.read(self.bus, (1920, 1080)), (0, 0, 1, .5), (400 / 3840, 1660 / 2160, 1000 / 3840, 500 / 2160))

    def test_overscan_is_centered(self):
        self.program(0, 0, 3840, 2160, crop=(696, 552))
        self.check(window.read(self.bus, (720, 576)), (12 / 720, 12 / 576, 696 / 720, 552 / 576), window.FULL)

    def test_wide_source_uses_two_paths(self):
        # Each path takes half of a line and 16 columns beyond the middle.
        for width in (3840, 2560):
            self.program(0, 0, 3840, 2160, crop=(width // 2 + 16, 2160))
            self.check(window.read(self.bus, (width, 2160)), window.FULL, window.FULL)
        self.program(0, 0, 3840, 2160, crop=(1840 + 16, 2070))
        self.check(window.read(self.bus, (3840, 2160)),
                   (80 / 3840, 45 / 2160, 3680 / 3840, 2070 / 2160), window.FULL)
        self.program(2840, 0, 1000, 1000, crop=(960 + 16, 2160))
        self.check(window.read(self.bus, (3840, 2160)), (0, 0, .5, 1), (2840 / 3840, 0, 1000 / 3840, 1000 / 2160))

    def test_crop_of_an_earlier_format_is_ignored(self):
        self.program(0, 0, 3840, 2160)
        self.assertEqual(window.read(self.bus, (3840, 2160)).source, window.FULL)
        for crop in ((720, 576), (1920, 1088), (0, 0)):
            self.program(0, 0, 3840, 2160, crop=crop)
            self.assertEqual(window.read(self.bus, (1920, 1080)).source, window.FULL)

    def test_window_beyond_the_panel_is_refused(self):
        for place in ((8, 0, 3840, 2160), (0, 8, 3840, 2160), (0, 0, 0, 2160), (0, 0, 3840, 0)):
            self.program(*place)
            self.assertIsNone(window.read(self.bus, (1920, 1080)))
        self.program(0, 0, 3842, 2160)  # rounding by the scaler
        self.assertIsNotNone(window.read(self.bus, (1920, 1080)))
        os.pwrite(self.bus, struct.pack("<I", 100 << 16 | 1920), window.COLUMN)
        self.assertIsNone(window.read(self.bus, (1920, 1080)))

    def test_fill_over_the_main_video(self):
        # Words of a shown picture, then of input, format and latency changes.
        for word, covered in ((0, False), (0x8000002e, False), (0x8000000e, False), (0x8000002c, True),
                              (0x8000000c, True)):
            os.pwrite(self.bus, struct.pack("<I", word), window.VIDEO)
            self.assertEqual(window.covered(self.bus), covered, hex(word))

    def test_changing_registers_are_refused(self):
        self.program(0, 0, 3840, 2160)
        words = iter(range(1, 9))
        with patch.object(window, "_word", side_effect=lambda *_: next(words)):
            self.assertIsNone(window.read(self.bus, (1920, 1080)))


if __name__ == "__main__":
    unittest.main()
