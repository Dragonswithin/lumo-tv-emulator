# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the optional lab decoder with a synthetic 10-bit constant raster."""

from contextlib import ExitStack
import os
import struct
import subprocess
import time
import unittest
from unittest.mock import patch

from sim import media, uhd


def encode(hdr):
    params = "pools=2:frame-threads=1:log-level=error:bframes=0:repeat-headers=1:lossless=1"
    if hdr:
        params += (":colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:range=limited"
                   ":master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,50)"
                   ":max-cll=1000,400")
    # Odd values would be lost in an 8-bit intermediate.
    pixels = b"".join(struct.pack("<H", code) * count for code, count in
                      ((321, 3840 * 2160), (511, 1920 * 1080), (513, 1920 * 1080)))
    return subprocess.check_output([
        "ffmpeg", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "yuv420p10le",
        "-s", "3840x2160", "-r", "24", "-i", "pipe:0", "-frames:v", "1",
        "-c:v", "libx265", "-preset", "ultrafast", "-x265-params", params, "-f", "hevc", "pipe:1",
    ], input=pixels, timeout=30)


class PageOwnership(unittest.TestCase):
    def test_replaced_page_retries_but_stale_binding_fails(self):
        engine = object.__new__(uhd.Engine)
        engine.ram, engine.fd = 1, 2
        token = struct.pack("<I", 1)
        for current in (bytes(4), token):
            with patch.object(os, "pread", side_effect=[token, bytes(uhd.HEADER.size), current]):
                if current == token:
                    with self.assertRaisesRegex(RuntimeError, "Missing UHD surface"):
                        engine.scanout(0)
                else:
                    self.assertIsNone(engine.scanout(0))


@unittest.skipUnless(os.environ.get("LUMO_CHECK_UHD") == "1", "Run make check-uhd with libx265 and FFmpeg")
class Decoder(unittest.TestCase):
    def test_hdr_metadata_and_page_ownership(self):
        stack = self.enterContext(ExitStack())
        ram = stack.enter_context(media.trial_disk("sx7ram", uhd.BASE + 4096 + uhd.SLOTS * (2 << 20)))
        engine = uhd.Engine(stack, ram, uhd.build(), 40)
        hdr, sdr = encode(True), encode(False)

        def submit(serial, payload, frame):
            slot = (serial - 1) % uhd.SLOTS
            self.assertLessEqual(len(payload), 2 << 20)
            os.pwrite(ram, payload, uhd.BASE + 4096 + slot * (2 << 20))
            os.pwrite(ram, struct.pack("<4I", len(payload), frame, 1, 0), uhd.BASE + 64 + slot * 16)
            os.pwrite(ram, struct.pack("<I", serial), uhd.BASE + 8)
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                engine.check()
                completed, failed = struct.unpack("<II", os.pread(ram, 8, uhd.BASE + 12))
                if completed == serial:
                    return failed != serial
                time.sleep(.005)
            self.fail("HEVC completion timed out")

        self.assertTrue(submit(1, hdr, 0))
        self.assertIsNone(engine.scanout(0))
        os.pwrite(ram, struct.pack("<I", 1), uhd.BASE + 24)
        info, preview = engine.scanout(1)
        self.assertEqual(info, uhd.Scanout(1, 0, 1000, 400, 1000, 50))
        self.assertEqual(len(preview), uhd.PREVIEW_BYTES)
        for point in ((0, 0), (3839, 2159)):
            self.assertEqual(engine.sample(info, *point), (321, 511, 513))
        self.assertFalse(submit(2, sdr, 24))
        self.assertTrue(submit(3, hdr, 48))
        os.pwrite(ram, struct.pack("<I", 3), uhd.BASE + 20)
        self.assertEqual(engine.scanout(0)[0].frame, 48)
        self.assertEqual(engine.scanout(1)[0], info)
        for serial in range(4, uhd.SLOTS + 2):
            self.assertTrue(submit(serial, hdr, serial * 24))
        with self.assertRaisesRegex(RuntimeError, "recycled"):
            engine.sample(info, 0, 0)
        with self.assertRaisesRegex(RuntimeError, "Missing UHD surface"):
            engine.scanout(1)
