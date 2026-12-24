# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the converter's picture settings: the record, its lines and what Panel draws.

Covers sim/picture_color.py and lumo_color() from build/bench.so with a record
written the way hardware/lumo-picture.h does. The messages are in tests/sx7a_frcx.c.
"""

import os
import unittest

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from PySide6.QtGui import QColor, QImage  # noqa: E402
from PySide6.QtWidgets import QApplication  # noqa: E402

from sim import media, picture_color  # noqa: E402
from sim.sx7a_widgets import Panel  # noqa: E402

NEUTRAL = picture_color.NEUTRAL
HUES = "#c00000", "#c0c000", "#00c000", "#00c0c0", "#0000c0", "#c000c0", "#808080"


def shown(colors=HUES, **settings):
    """The colors that lumo_color() makes of these."""
    image = QImage(len(colors), 8, QImage.Format_RGB32)
    for x, color in enumerate(colors):
        for y in range(image.height()):
            image.setPixelColor(x, y, QColor(color))
    recolor = picture_color.Colors()
    recolor.set(NEUTRAL._replace(contrast=1))  # Colors skips neutral settings, the table does not
    recolor.table = picture_color.table(NEUTRAL._replace(**settings))
    result = recolor.apply(image)
    return [result.pixelColor(x, 7).getRgb()[:3] for x in range(len(colors))]


class PictureColor(unittest.TestCase):
    def test_record(self):
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        self.assertIsNone(picture_color.read(video))
        self.assertEqual(picture_color.lines(None), ["No request"])
        words = [0] * (14 + 18 + 48)
        words[0], words[6], words[13], words[14 + 15], words[32 + 11], words[44 + 11] = 1024, -2048, 12, 40, 1023, 8
        os.pwrite(video, picture_color.REPORT.pack(5, b"COL1", *words, 5), picture_color.OFFSET)
        state = picture_color.read(video)
        self.assertEqual((state.contrast, state.gain, state.tuner[5]), (1024, (-2048, 0, 0), (40, 0, 0)))
        self.assertEqual((state.positions[11], state.lifts[0][11]), (1023, 8))
        lines = picture_color.lines(state)
        for line in ("Contrast      150%", "White gain    0% · 100% · 100%", "11 points     Changed",
                     "Yellow        +40 · 0 · 0"):
            self.assertIn(line, lines)

    def test_color_format(self):
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        for named, own, wrong, text in ((0, 0, False, "—"), (3, 0, False, "YCbCr 4:4:4 named"),
                                        (0, 4, False, "YCbCr 4:2:0"), (2, 4, False, "YCbCr 4:2:0 · used as YCbCr 4:2:2"),
                                        (1, 4, True, "YCbCr 4:2:0 · used as RGB"), (1, 1, False, "RGB")):
            os.pwrite(video, bytes((named, own)), picture_color.OFFSET + picture_color.REPORT.size)
            formats = picture_color.color_format(video)
            self.assertEqual((formats.misread, picture_color.format_line(formats)), (wrong, f"Color format  {text}"))

    def test_neutral_settings_change_nothing(self):
        self.assertTrue(picture_color.neutral(NEUTRAL) and picture_color.neutral(None))
        levels = [f"#{v:02x}{255 - v:02x}{v // 2:02x}" for v in range(256)]
        self.assertEqual(shown(levels), [QColor(level).getRgb()[:3] for level in levels])

    def test_white_balance_contrast_and_gamma(self):
        self.assertEqual(shown(gain=(-2048, 0, 0))[-1], (0, 128, 128))
        self.assertEqual(shown(contrast=-1024)[-1], (64, 64, 64))
        self.assertEqual(shown(offset=(0, 0, 2047))[-1], (128, 128, 255))
        self.assertEqual(shown(brightness=(-320,) * 3)[-1], (108, 108, 108))
        self.assertLess(shown(gamma=2)[-1][0], 128)
        self.assertGreater(shown(gamma=-4)[-1][0], 128)
        points = dict(positions=(0, 409, 511, 613, 1023), lifts=((0, 0, 160, 0, 0), (0,) * 5, (0,) * 5))
        self.assertEqual(shown(("#808080", "#202020"), **points), [(138, 128, 128), (32, 32, 32)])

    def test_color_and_tint_keep_gray(self):
        gray = shown(saturation=-64)
        self.assertTrue(all(max(color) - min(color) <= 1 for color in gray))
        red, *_, middle = shown(tint=-256)
        self.assertEqual(middle, (128, 128, 128))
        self.assertGreater(red[1], red[2])  # toward yellow

    def test_color_tuner_moves_one_color(self):
        plain = shown()
        tuner = ((0, 0, 0), (0, 0, 0), (200, 0, 0), (0, 0, 0), (0, 0, 0), (0, 0, 0))
        changed = [a != b for a, b in zip(plain, shown(tuner=tuner), strict=True)]
        self.assertEqual(changed, [False] * 4 + [True] + [False] * 2)
        duller = shown(tuner=((0, -200, 0),) + tuner[3:] + tuner[:2])[0]
        self.assertLess(duller[0], plain[0][0])
        self.assertGreater(duller[1], 0)

    def test_panel_recolors_the_source_only_in_its_view(self):
        self.app = QApplication.instance() or QApplication([])
        panel = Panel()
        self.addCleanup(panel.deleteLater)
        panel.present(None, None)
        panel.set_frame(b"\x80\x80\x80\xff" * 64 * 36, 64, 36)
        count = panel.pictures
        panel.set_colors(NEUTRAL._replace(gain=(-2048, 0, 0)))
        self.assertEqual(panel.capture(640).pixelColor(320, 180).getRgb()[:3], (128, 128, 128))
        self.assertEqual(panel.capture(640, colors=True).pixelColor(320, 180).getRgb()[:3], (0, 128, 128))
        panel.set_frame(b"\x40\x40\x40\xff" * 64 * 36, 64, 36)
        self.assertEqual(panel.capture(640, colors=True).pixelColor(320, 180).getRgb()[:3], (0, 64, 64))
        self.assertEqual(panel.pictures, count + 1)
        panel.set_colors(None)
        self.assertEqual(panel.capture(640, colors=True).pixelColor(320, 180).getRgb()[:3], (64, 64, 64))

        # A wrong color format is part of every capture: dark gray turns purple.
        panel.set_frame(b"\x1c\x1c\x1c\xff" * 64 * 36, 64, 36)
        panel.set_misread(True)
        self.assertEqual(panel.capture(640).pixelColor(320, 180).getRgb()[:3], (162, 0, 186))
        panel.set_misread(False)
        self.assertEqual(panel.capture(640).pixelColor(320, 180).getRgb()[:3], (28, 28, 28))


if __name__ == "__main__":
    unittest.main()
