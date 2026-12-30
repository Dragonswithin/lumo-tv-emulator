# SPDX-License-Identifier: GPL-2.0-or-later
"""One bad frame on the guest panel must leave a mark in the report."""

import unittest

try:
    import numpy as np
except ImportError:
    np = None
else:
    from tools.sideways_clips import CLIPS, frames
    from tools.sideways_panel import Trial, read


@unittest.skipIf(np is None, "Needs NumPy")
class Panel(unittest.TestCase):
    @staticmethod
    def chart(number, frame=0):
        sequence = frames(CLIPS[number])
        for _ in range(frame):
            next(sequence)
        pixels = np.frombuffer(next(sequence), np.uint8).reshape(400, 400, 3)
        if number == 0:
            return pixels[:, np.arange(706) * 400 // 706]
        return pixels

    def test_stretched_portrait(self):
        chart = self.chart(10, 1)
        trial = Trial(CLIPS[10])
        trial.accept(read(chart[:, np.arange(225) * 400 // 225]))
        self.assertFalse(trial.faults)
        trial.accept(read(chart[:, np.arange(711) * 400 // 711]))
        self.assertEqual(set(trial.faults), {"wrong aspect"})

    def test_panel(self):
        for turn in range(4):
            for mirror in (True, False):
                image = np.rot90(self.chart(8, 159), -turn)
                if mirror:
                    image = image[:, ::-1]
                # A portrait window with black bars and Player's controls across the bottom.
                panel = np.zeros((360, 640, 3), np.uint8)
                panel[:, 218:422] = image[np.ix_(np.arange(360) * 400 // 360, np.arange(204) * 400 // 204)]
                panel[275:340, 32:608] = (10, 23, 32)
                seen = read(panel)
                self.assertEqual((seen["frame"], seen["clip"], seen["mirrored"]), (159, 8, mirror))
                self.assertLess(seen["color_error"], 2)
                if not mirror:
                    self.assertEqual(seen["clockwise"], 90 * turn)

    def test_corruption(self):
        chart = self.chart(1, 37)
        self.assertIsNone(read(np.zeros_like(chart)))
        self.assertEqual(read(chart[:, :, ::-1])["frame"], 37)
        self.assertGreater(read(chart[:, :, ::-1])["color_error"], 28)
        chart[200:220, 110:120] = 235
        self.assertIn("error", read(chart))

    def test_partial_picture(self):
        panel = np.zeros((400, 720, 3), np.uint8)
        panel[:240, 260:460] = self.chart(10)[:240, ::2]
        self.assertIn("error", read(panel))

    def test_usb_grid_before_play(self):
        # The guest browser covers about 40% of the panel with placeholders.
        panel = np.full((360, 640, 3), (10, 23, 32), np.uint8)
        for i, color in enumerate(((46, 66, 115), (33, 85, 101), (96, 68, 119),
                                   (48, 88, 104), (109, 67, 76), (55, 87, 113))):
            panel[80:240, i * 104:i * 104 + 96] = color
        self.assertIsNone(read(panel))
        panel[:100, :160] = self.chart(10)[:100, :160]
        self.assertIn("error", read(panel))

    def test_unfinished_or_wrong_time(self):
        trial = Trial(CLIPS[0])
        trial.accept(read(self.chart(0, 1)), 0)
        trial.accept(read(self.chart(0, 59)), 100_000_000)
        trial.seek()
        trial.accept(read(self.chart(0, 15)), 200_000_000)
        self.assertFalse(trial.ok)
        self.assertFalse(trial.ended)
        self.assertIn("unexpected advance", trial.faults)

    def test_transitions(self):
        frames = [read(self.chart(0, i)) for i in (0, 1, 2, 20, 15, 16, 17, 58, 59)]
        for when in (None, 0, 4, 8):
            trial = Trial(CLIPS[0])
            for pos, frame in enumerate(frames):
                if pos == 4:
                    trial.seek()
                if when == pos:
                    trial.accept(read(np.rot90(self.chart(0, frame["frame"]))))
                trial.accept(frame)
                trial.accept(frame)
            self.assertEqual(len(trial.frames), 9)
            self.assertEqual(trial.ok, when is None, trial.line())
            if when is not None:
                self.assertIn("turned", trial.faults)
        trial = Trial(CLIPS[0])
        trial.accept(read(self.chart(1)))
        trial.accept(frames[2])
        trial.accept(frames[0])
        self.assertEqual(set(trial.faults), {"other clip", "out of order"})
