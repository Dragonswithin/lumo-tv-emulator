# SPDX-License-Identifier: GPL-2.0-or-later
"""Costs use measured decimal MB/s and actual bytes, including rereads."""
import os
import tempfile
import unittest

from sim import readback


class Costs(unittest.TestCase):
    def test_rates(self):
        size = 1920 * 1088 * 3 // 2
        for kind, threads, slow, fast in ((0, 1, 20.7, 20.7), (1, 1, 145, 145), (2, 1, 145, 145),
                                          (3, 1, 141, 141), (2, 2, 285, 285), (1, 3, 401, 420),
                                          (4, 1, 20.7, 145)):
            cores = [[size // threads if k == kind else 0 for k in range(5)] for _ in range(threads)]
            data = readback.estimate(cores)
            self.assertAlmostEqual(data["low_ms"], size / fast / 1000)
            self.assertAlmostEqual(data["high_ms"], size / slow / 1000)
            self.assertEqual(data["result"], "MISSED" if kind == 0 else "uncertain" if kind == 4 else "within")

    def test_snapshot(self):
        with tempfile.TemporaryFile() as f:
            f.truncate(1 << 20)
            fd = f.fileno()
            self.assertIsNone(readback.read(fd))
            counts = [1 << 32] * 20
            counts[0] += 690000  # one overloaded core despite the other three
            counts[6] += 100
            counts[12] += 100
            counts[18] += 100
            os.pwrite(fd, readback.HEADER.pack(readback.MAGIC, 2, 2, 0, 0), readback.PAGE)
            for serial in (1, 2):  # second entry torn during recycling
                frame = readback.FRAME.pack(serial, 0, 1, 0, 900000, 2, 1000, 600, *counts)
                os.pwrite(fd, frame, readback.PAGE + serial * len(frame))
            info = readback.read(fd)
            picture, = info["pictures"]
            self.assertEqual(picture["bytes"], [690000, 100, 100, 100, 0])
            self.assertIn("MISSED 33.3 ms", readback.describe(info)[1])
            self.assertEqual(picture["active"], 4)
