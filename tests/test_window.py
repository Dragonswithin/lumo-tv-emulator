# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the video window decoder against scaler registers.

Covers sim/sx7a_window.py. ORDERS are register words that the stock display
firmware wrote in the emulator, each beside the part of the source and the
place on the panel that were asked of it. Other tests change one word of
them. Drawing through the window is in tests/desktop_check.py.
"""

import os
import struct
import unittest
from unittest.mock import patch

from sim import media, sx7a_timing as timing, sx7a_window as window

UHD = (4640, 2200, 3840, 2160)
HD = (2200, 1125, 1920, 1080)
WORDS = (window.CROP, window.ZONES + 8, window.STEPS, window.LINES, window.COLUMN, window.COLUMNS,
         window.INPUT, window.START, window.END, window.WIDE_START, window.TAKEN)
# (source size, panel raster, words, left, right, top and bottom of the
# visible source, then of the panel). HDMI unless noted. Beyond an edge of the
# panel the firmware leaves out that part of the source.
WHOLE = (0x00f00437, 0x43010000, 0x4c010000, 0x04480010, 0x00fc0780, 0x00000780, 0x003804a8, 0x003a0140, 0x830707ba,
         0x07700013, 0x043a0784)
ORDERS = {
    "1080p whole": ((1920, 1080), HD, WHOLE, (0, 1920, 0, 1080), (0, 1920, 0, 1080)),
    "720p whole": ((1280, 720), HD, (0x00a002d0, 0x3200aaaa, 0x4c00aaaa, 0x04480010, 0x00fc0780, 0x780, 0x003804a8,
                   0x003a0140, 0x8307053a, 0x04f6000d, 0x02d20504), (0, 1280, 0, 720), (0, 1920, 0, 1080)),
    "480i, overscan, 4:3": ((720, 480), HD, (0x005561c4, 0x32007855, 0x4c006af1, 0x04480010, 0x01ec05a0, 0x5a0,
                            0x003804a9, 0x004c01a9, 0x840702f8, 0x02cc0007, 0x01d802d4),
                            (21.5, 698.5, 14.4, 465.6), (240, 1680, 0, 1080)),
    "2160p whole": ((3840, 2160), UHD, (0x00f2086f, 0x43010000, 0x4c010000, 0x08800010, 0x00fc0f00, 0xf00, 0x003804a8,
                    0x00380140, 0x830707c8, 0x078c0014, 0x08700794), (0, 3840, 0, 2160), (0, 3840, 0, 2160)),
    "decoded 720p, small": ((1280, 720), HD, (0x00a002d0, 0x33004a33, 0x4c004999, 0x01050036, 0x03830172, 0x172,
                            0x003804ac, 0x00380140, 0x03070538, 0x04f2000d, 0x02d00500),
                            (0, 1280, 0, 720), (647, 1017, 38, 245)),
    "decoded 1080p": ((1920, 1080), HD, (0x00f00437, 0x43010000, 0x4c010000, 0x04480010, 0x00fc0780, 0x780, 0x003804ac,
                      0x00380140, 0x030707b8, 0x076c0013, 0x04380780), (0, 1920, 0, 1080), (0, 1920, 0, 1080)),
    "decoded 360p, small": ((640, 360), UHD, (0x00500168, 0x3200d555, 0x4c006aaa, 0x052001c0,
        0x027c0300, 0x00040600, 0x003804ac, 0x00380140, 0x030702b8, 0x02780006, 0x016802a0),
        (0, 640, 0, 360), (384, 1920, 432, 1296)),
    "decoded 360p, beyond a corner": ((640, 360), UHD, (0x003c4110, 0x3200d57b, 0x4c006aa2, 0x088005f8,
        0x0b7c0240, 0x00040480, 0x003804ac, 0x00380140, 0x0307021c, 0x02780006, 0x011002a0),
        (0, 480, 0, 270), (2688, 3840, 1512, 2160)),
    "decoded 480p, cut above and below": ((640, 480), UHD, (0x00500168, 0x32005555, 0x4c002aaa, 0x08800010,
        0x00fc0780, 0x00040f00, 0x003804ac, 0x00380140, 0x030702b8, 0x02780006, 0x01a402a0),
        (0, 640, 60, 420), (0, 3840, 0, 2160)),
    "decoded 1080p on 2160p": ((1920, 1080), UHD, (0x00f00438, 0x42010000, 0x4c008000, 0x08800010,
        0x00fc0780, 0x00040f00, 0x003804ac, 0x00380140, 0x030707b8, 0x076c0013, 0x04380780),
        (0, 1920, 0, 1080), (0, 3840, 0, 2160)),
    "decoded 1080p, beyond a corner": ((1920, 1080), UHD, (0x00b4032a, 0x33006666, 0x4c00cccc, 0x088005f8,
        0x0b7c0240, 0x00040480, 0x003804ac, 0x00380140, 0x030705d8, 0x076c0013, 0x032a0780),
        (0, 1440, 0, 810), (2688, 3840, 1512, 2160)),
    "decoded 1080p, beyond the left": ((1920, 1080), UHD, (0x00a00438, 0x32009999, 0x4c00d555, 0x07a80298,
        0x00fc0300, 0x00040600, 0x003804ac, 0x02b80140, 0x030707b8, 0x076c0013, 0x04380780),
        (640, 1920, 0, 1080), (0, 1536, 648, 1944)),
    "decoded 1080p, lower half": ((1920, 1080), UHD, (0x00f0021c, 0x42010000, 0x4c008000, 0x08800448,
        0x00fc0780, 0x00040f00, 0x003804ac, 0x00380140, 0x030707b8, 0x076c0013, 0x021c0780),
        (0, 1920, 0, 540), (0, 3840, 1080, 2160)),
}


class Scaler(unittest.TestCase):
    def setUp(self):
        self.bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))

    def put(self, at, word):
        os.pwrite(self.bus, struct.pack("<I", word), at)

    def program(self, words=WHOLE, raster=HD):
        os.pwrite(self.bus, timing.RASTER.pack(*raster), timing.RASTER_AT)
        for at, word in zip(WORDS, words, strict=True):
            self.put(at, word)

    def check(self, size, raster, source, panel, slack=.6):
        got = window.read(self.bus, size)
        for part, wanted, full in ((got.source, source, size), (got.panel, panel, raster[2:])):
            for axis in (0, 1):
                self.assertAlmostEqual(part[axis] * full[axis], wanted[2 * axis], delta=slack)
                self.assertAlmostEqual((part[axis] + part[axis + 2]) * full[axis], wanted[2 * axis + 1], delta=slack)
        return got

    def test_orders_come_back(self):
        for name, (size, raster, words, source, panel) in ORDERS.items():
            with self.subTest(name):
                self.program(words, raster)
                self.assertEqual(self.check(size, raster, source, panel).bands, ())

    def test_a_cut_on_one_side(self):
        # Parts of a 1080p source, 2000 parts wide, drawn over the whole
        # panel. Two more columns are taken on a side that is cut.
        for start, end, source in ((0x00980140, 0x830707ba, (96, 1920)), (0x00680140, 0x8307078c, (48, 1872)),
                                   (0x003a0140, 0x8307075c, (0, 1824))):
            count = (end & 0xffff) - (start >> 16)
            self.program((count << 13 | 1079, 0x3200f333, *WHOLE[2:7], start, end, *WHOLE[9:]))
            self.check((1920, 1080), HD, (*source, 0, 1080), (0, 1920, 0, 1080))

    def test_wide_source_cut_on_one_side(self):
        _, raster, words, *_ = ORDERS["2160p whole"]
        self.program((0x00e6086f, 0x3200f333, *words[2:9], 0x084c00d4, 0x08700854), raster)
        self.check((3840, 2160), UHD, (192, 3840, 0, 2160), (0, 3840, 0, 2160))
        # 4096 columns are reduced to 3840 before the scaler.
        self.assertAlmostEqual(window.read(self.bus, (4096, 2160)).source[0], .05, places=3)

    def test_uneven_stretch(self):
        _, raster, words, *_ = ORDERS["480i, overscan, 4:3"]
        words = list(words)
        words[1], words[4], words[5] = 0x32004634, 0x00fc0780, 0x780
        self.program(words, raster)
        for index, word in ((0, 0x03c98000), (1, 0x081003c9), (3, 0x0007efdc), (4, 0xfffffde7), (5, 0x0100643f),
                            (8, 0x0500643f), (10, 0xfffffde7)):
            self.put(window.ZONES + 4 * index, word)
        self.put(window.TOTAL, 0x00012792)
        bands = self.check((720, 480), HD, (21, 699, 14.4, 465.6), (0, 1920, 0, 1080), slack=1).bands
        shares = [band[1] for band in bands]
        self.assertAlmostEqual(sum(shares), 1)
        self.assertEqual(shares[:24], sorted(shares[:24]))
        self.assertAlmostEqual(shares[0], shares[-1], places=3)
        self.assertGreater(shares[24], 1.3 * shares[0])

    def test_bank_in_use(self):
        """The firmware writes the bank that is not in use. The chip changes over at a frame."""
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        self.program()
        banked = window.CROP, window.ZONES + 8, window.STEPS
        for at, word in zip(banked, (0x00a002d0, 0x3200aaaa, 0x4c00aaaa), strict=True):
            self.put(at - window.FIRST_BANK, word)
        for at, word in ((window.END, 0x8307053a), (window.TAKEN, 0x02d20504)):
            self.put(at, word)
        self.assertEqual([at - window.FIRST_BANK for at in banked], [0x0930049c, 0x09300470, 0x093004a4])
        for bank, whole in ((1, 720), (2, 1080), (0, 1080)):
            os.pwrite(video, struct.pack("<I", bank), window.BANK)
            size = (1280, 720) if whole == 720 else (1920, 1080)
            got = window.read(self.bus, size, video)
            self.assertAlmostEqual(got.source[3] * size[1], whole, delta=.6)
            self.assertFalse(window.unset(self.bus, video))
        self.put(window.CROP - window.FIRST_BANK, 0)
        self.assertFalse(window.unset(self.bus, video))
        os.pwrite(video, struct.pack("<I", 1), window.BANK)
        self.assertTrue(window.unset(self.bus, video))

    def test_reset_values(self):
        self.program((0, 0x00010000, 0x4c010000, 0x04480010, 0x00fa0f00, 0x00030f00, 0x003804a8, 0x00380049, 0x830707b8,
                      0, 0))
        self.assertTrue(window.unset(self.bus))
        self.assertIsNone(window.read(self.bus, (1920, 1080)))
        self.program()
        self.assertFalse(window.unset(self.bus))
        self.assertIsNone(window.read(self.bus, (0, 0)))

    def test_crop_of_an_earlier_format_is_ignored(self):
        self.program()
        for size in ((3840, 2160), (1280, 720), (720, 576)):
            self.assertEqual(window.read(self.bus, size).source, window.FULL)

    def test_window_beyond_the_panel_is_refused(self):
        for at, word in ((window.COLUMN, 0x01040780), (window.LINES, 0x04500018), (window.COLUMNS, 0),
                         (window.LINES, 0x00100010), (window.COLUMN, 0x00640780)):
            self.program()
            self.put(at, word)
            self.assertIsNone(window.read(self.bus, (1920, 1080)))
        self.program()
        self.put(window.LINES, 0x0447000f)  # a cut above and below starts one line higher
        self.assertIsNotNone(window.read(self.bus, (1920, 1080)))

    def test_fill_over_the_main_video(self):
        # Words of a shown picture, then of input, format and latency changes.
        for word, covered in ((0, False), (0x8000002e, False), (0x8000000e, False), (0x8000002c, True),
                              (0x8000000c, True)):
            self.put(window.VIDEO, word)
            self.assertEqual(window.covered(self.bus), covered, hex(word))

    def test_changing_registers_are_refused(self):
        self.program()
        words = iter(range(1, 99))
        with patch.object(window, "_word", side_effect=lambda *_: next(words)):
            self.assertIsNone(window.read(self.bus, (1920, 1080)))


if __name__ == "__main__":
    unittest.main()
