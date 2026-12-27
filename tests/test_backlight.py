# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the backlight record, its lines in the board monitor, the shade, the LED zones and the graphics factor.

Covers sim/backlight.py, sim/dimming.py, Panel.shade() and Panel.set_factor() in sim/sx7a_widgets.py with a
record written the way hardware/lumo-backlight.h does. The duty calculation
itself is in tests/sx7a_frcx.c. Qt runs offscreen.
"""

import os
import unittest

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from sim import backlight, media  # noqa: E402

SEEN = backlight.SEEN


class Record(unittest.TestCase):
    def test_settings_reach_the_monitor(self):
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        self.assertIsNone(backlight.read(video))
        self.assertEqual(backlight.lines(None), ["No request"])
        os.pwrite(video, backlight.REPORT.pack(3, b"BKL1", SEEN | 40, SEEN | 1, SEEN | 9000, SEEN | 1, 0, 6,
                                               1024, 16384, 3), backlight.OFFSET)
        state = backlight.read(video)
        self.assertEqual((state.level, state.sensor, state.clear_action, state.light), (40, 9000, None, .25))
        lines = backlight.lines(state)
        for line in ("Level         40", "Auto mode     Low", "Follows       Sensor", "LED zones     On · 8 by 8",
                     "Clear Action  —", "Light         25.0%"):
            self.assertIn(line, lines)

    def test_unknown_level_leaves_full_light(self):
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        os.pwrite(video, backlight.REPORT.pack(1, b"BKL1", 0, SEEN, 0, 0, 0, 0, 615, 0, 1), backlight.OFFSET)
        self.assertEqual(backlight.shade(backlight.read(video).light), 0)


class Shade(unittest.TestCase):
    def test_converter_weakens_its_graphics_layer(self):
        import struct
        from PySide6.QtWidgets import QApplication
        from sim import board_counters, sx7_display
        from sim.sx7a_widgets import Panel

        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        self.assertEqual(board_counters.layer_factor(video), 1)
        os.pwrite(video, struct.pack("<I", 1 << 31 | 0x400), board_counters.FACTOR_OFFSET)
        self.assertEqual(board_counters.layer_factor(video), .5)
        self.app = QApplication.instance() or QApplication([])
        panel = Panel()
        # Half transparent white over a red source.
        panel.present(b"\xff\xff\xff\x80" * (sx7_display.SIZE // 4), "#ff0000")
        def color():
            return panel.capture(640).pixelColor(320, 180).getRgb()[:3]
        self.assertEqual(color(), (255, 128, 128))
        panel.set_factor(.5)  # the source below shines through as before
        for value, wanted in zip(color(), (191, 64, 64), strict=True):
            self.assertAlmostEqual(value, wanted, delta=2)
        panel.present(b"\xff\xff\xff\x80" * (sx7_display.SIZE // 4), "#ff0000", direct=True)
        self.assertEqual(color(), (255, 128, 128))

    def test_view_dims_and_capture_does_not(self):
        from PySide6.QtGui import QImage
        from PySide6.QtWidgets import QApplication
        from sim.sx7a_widgets import Panel

        self.app = QApplication.instance() or QApplication([])
        panel = Panel()
        panel.resize(640, 360)
        panel.present(None, None)
        white = QImage(64, 36, QImage.Format_RGB32)
        white.fill(0xFFFFFFFF)
        panel.pattern = white
        count = panel.pictures
        panel.shade(backlight.shade(.25))
        # A quarter of the light is about 53% of the value at gamma 2.2.
        self.assertAlmostEqual(panel.grab().toImage().pixelColor(320, 180).red(), 255 * .25 ** (1 / 2.2), delta=2)
        self.assertEqual(panel.capture(640).pixelColor(320, 180).red(), 255)
        self.assertEqual(panel.pictures, count)
        panel.shade(0)
        self.assertEqual(panel.grab().toImage().pixelColor(320, 180).red(), 255)

    def test_zones_follow_the_picture(self):
        from PySide6.QtCore import Qt
        from PySide6.QtGui import QImage, QPainter
        from PySide6.QtWidgets import QApplication
        from sim.sx7a_widgets import Panel

        self.app = QApplication.instance() or QApplication([])
        panel = Panel()
        panel.resize(640, 360)
        panel.present(None, None)
        image = QImage(640, 360, QImage.Format_RGB32)
        image.fill(Qt.black)
        with QPainter(image) as p:
            p.fillRect(0, 0, 320, 360, Qt.white)
            p.fillRect(600, 180, 2, 2, Qt.white)  # too small to light its zone
        panel.pattern = image
        panel.shade(0, True)
        zones = panel.dimming.zones
        self.assertEqual(len(zones), 64)
        self.assertEqual(zones[0], 1)
        self.assertLess(zones[7], .03)
        view = panel.grab().toImage()
        self.assertEqual(view.pixelColor(40, 180).red(), 255)
        self.assertLess(view.pixelColor(601, 181).red(), 128)
        self.assertEqual(panel.capture(640).pixelColor(601, 181).red(), 255)
        image.fill(Qt.white)
        panel.pattern = image
        panel.measure()
        self.assertTrue(.03 < panel.dimming.zones[7] < .5)  # brighter light comes gradually
        self.assertTrue(panel.meter.isActive())
        panel.shade(0)
        self.assertEqual(panel.grab().toImage().pixelColor(601, 181).red(), 255)


if __name__ == "__main__":
    unittest.main()
