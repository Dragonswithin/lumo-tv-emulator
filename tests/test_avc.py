# SPDX-License-Identifier: GPL-2.0-or-later
"""H.264 pictures as seen by a reader of the guest's frame stores."""

from contextlib import ExitStack
import shutil
import subprocess
import unittest

from sim import decoder
from tests.test_decoder import Firmware, PITCH, RELEASE, SHOW


@unittest.skipUnless(shutil.which("ffmpeg") and decoder.build(), "Needs a C compiler, FFmpeg and its headers")
class Avc(unittest.TestCase):
    def setUp(self):
        self.fw = Firmware(self.enterContext(ExitStack()))

    def test_readback(self):
        """Keep a frame while the next ones play. Release it and see its store reused."""
        width, height, count = 318, 174, 8
        size = width * height * 3 // 2
        ffmpeg = ["ffmpeg", "-loglevel", "error"]
        clip = subprocess.check_output(
            [*ffmpeg, "-f", "lavfi", "-i", f"testsrc2=size={width}x{height}:rate=15",
             "-frames:v", str(count), "-c:v", "libx264", "-bf", "0", "-refs", "1", "-f", "h264", "pipe:1"],
            timeout=30)
        pixels = subprocess.check_output(
            [*ffmpeg, "-f", "h264", "-i", "pipe:0", "-pix_fmt", "nv12", "-f", "rawvideo", "pipe:1"],
            input=clip, timeout=30)
        self.assertEqual(len(pixels), count * size)
        for pitch in (PITCH, 1920):
            with self.subTest(pitch=pitch):
                self.check_frames(clip, pixels, width, height, count, pitch)

    def check_frames(self, clip, pixels, width, height, count, pitch):
        fw = self.fw
        rows = (height + 15) & ~15
        size = width * height * 3 // 2

        def read(frame):
            _, address, offset = frame[:3]
            self.assertEqual(offset, pitch * rows)
            base = address - 0x30000000  # AV window to ARM physical RAM
            return b"".join(fw.ram[at:at + width]
                            for plane, lines in ((base, height), (base + offset, height // 2))
                            for at in range(plane, plane + lines * pitch, pitch))

        fw.boot()
        fw.feed(clip)
        fw.put(0x44, pitch)
        fw.open(1, stores=2, end=True, rows=rows)
        self.assertEqual(fw.get(0x1350, 16)[3:5], (height, width))
        for i in range(count):
            fw.picture()
            frame = fw.expect(SHOW)
            self.assertEqual(read(frame), pixels[i * size:(i + 1) * size])
            if i == 0:
                held = frame
                continue
            if i < 5:
                self.assertNotEqual(frame[1], held[1])
                self.assertEqual(read(held), pixels[:size])
                if i == 4:
                    fw.command(RELEASE, *held[:3])
            if i == 5:
                self.assertEqual(frame[1], held[1])
            fw.command(RELEASE, *frame[:3])
