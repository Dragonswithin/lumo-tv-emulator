# SPDX-License-Identifier: GPL-2.0-or-later
"""Pictures that are coded as two separate fields, in the stream decoder.

Broadcasts use them, but FFmpeg's encoders cannot make any. So this file
writes a small H.264 stream itself, with every macroblock stored as plain
samples. The two fields of a frame have levels of their own. The decoder has
to report them as one picture and to interleave their lines. On an interlaced
scan it shows each field as a picture of its own.

`test_decoder.Firmware` plays the firmware's part and needs the same tools.
"""

from contextlib import ExitStack
import shutil
import unittest

from sim import decoder
from tests.test_decoder import HEIGHT, INTRA, PITCH, RELEASE, WIDTH, Firmware

ROWS = HEIGHT + 31 & ~31  # a field has whole macroblocks too


class Bits:
    """Bits of one NAL unit, most significant first."""

    def __init__(self):
        self.text = ""

    def fixed(self, *fields):
        """Append pairs of a value and its number of bits."""
        self.text += "".join(f"{value:0{count}b}" for value, count in fields)
        return self

    def golomb(self, *values):
        """Append unsigned Exp-Golomb codes. A signed zero has the same code."""
        for value in values:
            code = f"{value + 1:b}"
            self.text += "0" * (len(code) - 1) + code
        return self

    def data(self, stop=False):
        """Fill the last byte with zeros, after a stop bit at the end of a unit."""
        text = self.text + "1" * stop
        text += "0" * (-len(text) % 8)
        return int(text, 2).to_bytes(len(text) // 8, "big")


def unit(header, payload):
    """Add a start code, and escape what could look like one."""
    body, zeros = bytearray(), 0
    for value in payload:
        if zeros >= 2 and value <= 3:
            body.append(3)
            zeros = 0
        body.append(value)
        zeros = 0 if value else zeros + 1
    return b"\0\0\0\1" + bytes([header]) + body


def parameters():
    """Main profile, level 3, one reference frame. Frames come out as coded."""
    sequence = Bits().fixed((77, 8), (0, 8), (30, 8)).golomb(0, 0, 2, 1).fixed((0, 1))
    sequence.golomb(WIDTH // 16 - 1, ROWS // 32 - 1)
    sequence.fixed((0b001, 3), (1, 1)).golomb(0, 0, 0, (ROWS - HEIGHT) // 4).fixed((0, 1))
    pictures = Bits().golomb(0, 0).fixed((0, 2)).golomb(0, 0, 0).fixed((0, 3)).golomb(0, 0, 0).fixed((0b100, 3))
    return unit(0x67, sequence.data(stop=True)) + unit(0x68, pictures.data(stop=True))


def field(frame, bottom):
    """One field of a constant level. The first one of a stream is an IDR picture."""
    first = not frame and not bottom
    head = Bits().golomb(0, 7, 0).fixed((frame % 16, 4), (1, 1), (bottom, 1))
    if first:
        head.golomb(0).fixed((0, 1))
    head.fixed((0, 1)).golomb(0, 1)
    samples = bytes([level(frame, bottom)]) * 256 + bytes([100]) * 64 + bytes([150]) * 64
    # Macroblock type 25 has plain samples from the next whole byte on.
    blocks = [Bits().golomb(25).data() + samples] * ((WIDTH // 16) * (ROWS // 32))
    blocks[0] = head.golomb(25).data() + samples
    return unit(0x65 if first else 0x61, b"".join(blocks) + b"\x80")


def level(frame, bottom):
    return 40 + 8 * frame + 4 * bottom


def pairs(*numbers):
    return b"".join(field(n, bottom) for n in numbers for bottom in (0, 1))


def frames(count):
    return parameters() + pairs(*range(count))


@unittest.skipUnless(shutil.which("ffmpeg") and decoder.build(), "Needs a C compiler, FFmpeg and its headers")
class Fields(unittest.TestCase):
    def setUp(self):
        self.fw = Firmware(self.enterContext(ExitStack()))
        self.fw.boot()

    def check(self, *numbers):
        """Decode to the end and expect these frames. Compares every tenth column."""
        fw, shown, last = self.fw, [], False
        while not last:
            last = fw.picture()[4] == 0x666
            for frame in fw.shown:
                number = (fw.sample(frame, 0, 0)[0] - level(0, 0)) // 8
                for y in (0, 1, 2, 3, HEIGHT - 2, HEIGHT - 1):
                    for x in range(0, WIDTH, 10):
                        self.assertEqual(fw.sample(frame, x, y)[0], level(number, y & 1), (number, x, y))
                self.assertEqual(fw.sample(frame, 0, 0)[1:], (100, 150))
                fw.command(RELEASE, *frame[:3])
                shown.append(number)
            fw.shown.clear()
        self.assertEqual(shown, list(numbers))
        self.assertEqual(*fw.input()[:2])

    def test_two_fields_are_one_picture(self):
        fw = self.fw
        fw.feed(frames(6))
        fw.open(1, end=True, rows=ROWS)
        # The read pointer moves past both fields at once.
        start = fw.input()[1]
        self.assertEqual(fw.picture()[7:9], (HEIGHT, WIDTH))
        self.assertEqual(fw.input()[1] - start, len(frames(1)))
        self.assertEqual(fw.get(0x1350, 16)[10], ROWS)
        self.check(*range(6))

    def test_each_field_is_shown_as_a_picture(self):
        """Without earlier fields the lines of the other field are rebuilt from this one."""
        fw = self.fw
        fw.feed(frames(3))
        fw.open(1, end=True, rows=ROWS)
        while len(fw.shown) < 2:
            fw.picture()
        luma = fw.shown[1][1]
        for field, bottom in ((1, 0), (2, 1)):
            _, width, height, pixels = fw.scan(luma + bottom * PITCH, field=(field, 0, 0, 0))
            self.assertEqual((width, height), (WIDTH, HEIGHT))
            self.assertEqual(pixels[:4] * (WIDTH * HEIGHT), pixels)
            green = 1192 * (level(1, bottom) - 16) + 512 + 401 * 28 - 832 * 22
            self.assertEqual(pixels[1], green >> 10)

    def test_lone_field_goes_with_the_next_picture(self):
        """Its frame has no store of its own and is not shown."""
        fw = self.fw
        lone = field(1, 0)
        fw.feed(frames(1) + lone + pairs(2, 3))
        fw.open(1, end=True, rows=ROWS)
        fw.picture()
        start = fw.input()[1]
        fw.picture()
        self.assertEqual(fw.input()[1] - start, len(lone + pairs(2)))
        self.check(0, 2, 3)

    def test_flush_between_two_fields(self):
        """The lone field belongs to the old place. Nothing of it may count later."""
        fw = self.fw
        for units in (3, 4):
            with self.subTest(units=units):
                fw.boot()
                fw.feed(frames(1) + field(1, 0) + field(1, 1)[:100 * (units - 3)])
                fw.open(1, rows=ROWS)
                fw.picture()
                fw.command(5, 3)
                fw.quiet(5, 17)
                fw.seek(b"")
                start = fw.input()[1]
                fw.feed(frames(4))
                fw.picture(INTRA)
                self.assertEqual(fw.input()[1] - start, len(frames(1)))
                fw.put(0x50, 1 | 1 << 31)
                self.check(*range(4))


if __name__ == "__main__":
    unittest.main()
