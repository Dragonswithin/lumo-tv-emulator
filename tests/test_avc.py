# SPDX-License-Identifier: GPL-2.0-or-later
"""H.264 pictures as seen by a reader of the guest's frame stores."""

from contextlib import ExitStack
import shutil
import subprocess
import unittest

from sim import decoder, readback, sx7a_ledger
from tests.test_decoder import (ANY, DECODE, END, PARSE, PITCH, RELEASE, SHOW, START, STARTED, STOP, STOPPED,
                                Firmware, encode)


@unittest.skipUnless(shutil.which("ffmpeg") and decoder.build(), "Needs a C compiler, FFmpeg and its headers")
class Avc(unittest.TestCase):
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
            with self.subTest(pitch=pitch), ExitStack() as stack:
                self.check_frames(Firmware(stack, profile_reads=True), clip, pixels, width, height, count, pitch)

    def check_frames(self, fw, clip, pixels, width, height, count, pitch):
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
            record = readback.FRAME.unpack_from(fw.video, readback.PAGE + (i + 1) * readback.FRAME.size)
            self.assertEqual(record[:8], (i + 1, i + 1, 0, frame[1] - 0x30000000,
                                          pitch * rows * 3 // 2, frame[0], pitch, rows))
            if i:
                live = readback.FRAME.unpack_from(fw.video, readback.PAGE + readback.FRAME.size)[1]
                self.assertEqual(live, int(i < 5))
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

    def test_limits(self):
        """Check the measured boundaries, with enough space even for a refused picture."""
        for width, height in ((1920, 1080), (1080, 1088), (1080, 1104), (2224, 1088)):
            with self.subTest(width=width, height=height), ExitStack() as stack:
                fw = Firmware(stack)
                fw.boot()
                fw.put(0x44, (width + 127) & ~127)
                fw.feed(encode("libx264", 3, "-bf", "0", "-preset", "ultrafast", size=(width, height)))
                if height > 1088:
                    fw.put(0x50, 1 | END)
                    fw.command(START)
                    fw.expect(STARTED)
                    fw.command(PARSE)
                    fw.wait(lambda: sx7a_ledger.read(fw.video_fd).refused)
                    fw.quiet()
                else:
                    fw.open(1, end=True, rows=1088)
                    if width <= 1920:
                        for _ in range(3):
                            fw.picture()
                            fw.expect(SHOW)
                        self.assertEqual(*fw.input()[:2])
                        continue
                    fw.picture()
                    fw.command(DECODE, ANY)
                    fw.quiet()
                self.assertFalse(fw.shown)
                ledger = sx7a_ledger.read(fw.video_fd)
                refused, = ledger.refused
                self.assertEqual((refused.place, refused.reads), (sx7a_ledger.REFUSED_AVC_SIZE, 1))
                self.assertIn(f"coded size {(width + 15) & ~15} × {height}", "\n".join(sx7a_ledger.describe(ledger)))
                fw.command(STOP)
                fw.expect(STOPPED)

    def test_cropped_resize(self):
        """Even when cropped down to 1088 lines, a new 1104-line sequence stops MVC until a flush."""
        good = encode("libx264", 2, "-g", "1")
        tall = encode("libx264", 2, "-g", "1", "-bsf:v", "h264_metadata=crop_bottom=16", size=(320, 1104))
        fw = Firmware(self.enterContext(ExitStack()))
        fw.boot()
        fw.feed(good + tall)
        fw.open(11, end=True)
        for _ in range(2):
            fw.picture()
            fw.command(RELEASE, *fw.expect(SHOW)[:3])
        before = fw.input()[1]
        fw.command(DECODE, ANY)
        refused, = fw.wait(lambda: sx7a_ledger.read(fw.video_fd).refused)
        self.assertEqual((refused.place, refused.first), (sx7a_ledger.REFUSED_AVC_SIZE, 320 << 16 | 1104))
        fw.quiet()
        self.assertEqual(fw.input()[1], before)
        fw.seek(good)
        fw.picture()
        fw.expect(SHOW)
