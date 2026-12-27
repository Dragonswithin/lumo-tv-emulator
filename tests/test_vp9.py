# SPDX-License-Identifier: GPL-2.0-or-later
"""Drive the VP9 decoder of the decoder process as the AV firmware does.

The test reads the frame headers itself, as the firmware has to, and gives
the block one frame at a time through its registers. Streams are synthetic
and coded by libvpx. The ffmpeg program decodes the same files on its own to
supply the expected samples. It needs a C compiler and FFmpeg with its
development files and libvpx. Otherwise the tests are skipped, because the
decoder is optional.
"""

from contextlib import ExitStack
import shutil
import struct
import subprocess
import tempfile
import unittest

from sim import decoder, sx7a_pman
from tests.test_decoder import COMMANDS, Firmware, store_words

RUNS, DONE, STATUS = 14, 15, 16  # words at AVD_PAGE, hardware/lumo-g2.h
REGISTERS = 0x01010000  # in the register file
GUARD = 0x05005000      # memory guard of the first bank of RAM, hardware/lumo-pman.h
READY, ERROR = 1 << 12, 1 << 16
VP9, ROWS = 13 << 27, 1 << 16
STREAM = 0x10C00000
LUMA, CHROMA = 0x12380000, 0x81600000  # one plane in each bank of RAM
STORE = 1 << 20


def file_offset(address):
    return address - 0x20000000 if address >= 0x80000000 else address


class Header:
    """The uncompressed header of a frame."""

    def __init__(self, data, size=None):
        self.data, self.at = data, 0
        assert self.take(2) == 2 and self.take(2) == 0
        self.slot = self.take(3) if self.take(1) else None
        if self.slot is not None:
            return
        self.key = not self.take(1)
        self.shown = self.take(1)
        resilient = self.take(1)
        self.refresh, self.size, intra = 255, size, self.key
        if self.key:
            assert self.take(24) == 0x498342
            self.take(4)
            self.size = self.take(16) + 1, self.take(16) + 1
        else:
            intra = 0 if self.shown else self.take(1)
            self.take(0 if resilient else 2)
            assert not intra or self.take(24) == 0x498342
            self.refresh = self.take(8)
            if not intra:
                self.take(12)
            if intra or not any(self.take(1) for _ in range(3)):
                self.size = self.take(16) + 1, self.take(16) + 1
        self.optional(32)
        if not intra:
            self.take(1)
            if not self.take(1):
                self.take(2)
        self.take(2 if resilient else 4)
        self.level, self.sharpness = self.take(6), self.take(3)
        if self.take(1) and self.take(1):
            for _ in range(6):
                self.optional(7)
        self.quantizer = self.take(8)
        for _ in range(3):
            self.optional(5)
        self.segments = self.take(1)
        if self.segments:
            if self.take(1):
                for _ in range(7):
                    self.optional(8)
                if self.take(1):
                    for _ in range(3):
                        self.optional(8)
            if self.take(1):
                self.take(1)
                for _ in range(8):
                    for bits in (9, 7, 2, 0):
                        self.optional(bits)
        blocks = self.size[0] + 63 >> 6
        split = max(0, (blocks - 1).bit_length() - 6)
        while split < max(0, (blocks // 4).bit_length() - 1) and self.take(1):
            split += 1
        if self.take(1):
            self.take(1)
        self.compressed = self.take(16)
        self.tiles = (self.at + 7) // 8 + self.compressed

    def take(self, count):
        value = 0
        for _ in range(count):
            value = value << 1 | self.data[self.at // 8] >> 7 - self.at % 8 & 1
            self.at += 1
        return value

    def optional(self, count):
        if self.take(1):
            self.take(count)


def ffmpeg(*args, data=b""):
    return subprocess.run(["ffmpeg", "-loglevel", "error", *args], input=data, stdout=subprocess.PIPE, check=True,
                          timeout=60).stdout


def encode(width, height, frames, *options):
    """Return the packets of a synthetic stream: a gradient that moves with a coarse pattern on top."""
    raw = bytearray()
    for n in range(frames):
        for w, h, step in ((width, height, 8), *((width + 1 >> 1, height + 1 >> 1, 4),) * 2):
            row = bytes((x + 5 * n >> 1) + 60 * (x // step + n & 1) & 255 for x in range(w + h))
            raw += b"".join(row[y:y + w] for y in range(h))
    return packets(ffmpeg("-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", f"{width}x{height}", "-r", "25", "-i", "pipe:0",
                          "-c:v", "libvpx-vp9", *(options or ("-deadline", "realtime", "-cpu-used", "8")),
                          "-f", "ivf", "pipe:1", data=bytes(raw)))


def packets(ivf):
    result, at = [], struct.unpack_from("<H", ivf, 6)[0]
    while at < len(ivf):
        size, = struct.unpack_from("<I", ivf, at)
        result.append(ivf[at + 12:at + 12 + size])
        at += 12 + size
    return result


def split(packet):
    """Cut a superframe into its frames, as the firmware does."""
    mark = packet[-1]
    count, wide = (mark & 7) + 1, (mark >> 3 & 3) + 1
    index = 2 + count * wide
    if mark & 0xE0 != 0xC0 or len(packet) < index or packet[-index] != mark:
        return [packet]
    frames, at = [], 0
    for n in range(count):
        size = int.from_bytes(packet[len(packet) - index + 1 + n * wide:][:wide], "little")
        frames.append(packet[at:at + size])
        at += size
    return frames


def decoded(stream, width, height):
    """Return the frames that the ffmpeg program decodes from these packets."""
    ivf = struct.pack("<4sHH4sHHIIII", b"DKIF", 0, 32, b"VP90", width, height, 25, 1, len(stream), 0)
    for n, packet in enumerate(stream):
        ivf += struct.pack("<IQ", len(packet), n) + packet
    raw = ffmpeg("-f", "ivf", "-i", "pipe:0", "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "nv12",
                 "pipe:1", data=ivf)
    size = width * height + (width + 1) // 2 * 2 * ((height + 1) // 2)
    assert len(raw) % size == 0
    return [raw[at:at + size] for at in range(0, len(raw), size)]


class Core(Firmware):
    """The AV firmware's part for one stream."""

    def __init__(self, stack):
        super().__init__(stack)
        self.at, self.count, self.size = STREAM + 5, 0, None
        self.slots = [None] * 8

    def registers(self, **words):
        for number, value in words.items():
            store_words(self.bus, REGISTERS + 4 * int(number[1:]), value)

    def start(self):
        """Set the start bit, as hardware/lumo-g2.h passes it on."""
        self.bump(RUNS, self.word(RUNS) + 1 | 1)
        self.bump(COMMANDS)
        return self.word(RUNS)

    def result(self):
        run = self.word(RUNS)
        self.wait(lambda: self.word(DONE) == run)
        self.bump(RUNS)
        return self.word(STATUS)

    def prepare(self, frame, at=None, **changes):
        """Copy one frame to the stream buffer and set the registers up."""
        head = Header(frame, self.size)
        self.size = head.size
        columns, rows = (n + 7 >> 3 for n in head.size)
        at = self.at if at is None else at
        self.at = at + len(frame) + 3
        self.ram[file_offset(at):file_offset(at) + len(frame)] = frame
        tiles = at + head.tiles
        base = tiles & ~15
        store = self.count % 16 * STORE
        self.count += 1
        self.registers(**{"r3": VP9 | ROWS, "r4": columns << 19 | rows << 6, "r5": tiles - base << 28,
                          "r6": at + len(frame) - base, "r11": head.sharpness << 21,
                          "r14": head.level << 18 | (0 if head.segments else head.quantizer), "r169": base,
                          "r175": LUMA + store, "r177": CHROMA + store, **changes})
        return head, store

    def planes(self, store, size):
        """Read a stored frame back as packed rows."""
        width, height = size
        pitch, data = (width + 7 & ~7) + 15 & ~15, b""
        for plane, row, rows in ((LUMA, width, height), (CHROMA, (width + 1) // 2 * 2, (height + 1) // 2)):
            for y in range(rows):
                at = file_offset(plane + store) + y * pitch
                data += self.ram[at:at + row]
        return data

    def play(self, stream):
        """Decode packets and return the samples in the order of display."""
        shown = []
        for frame in (frame for packet in stream for frame in split(packet)):
            head = Header(frame, self.size)
            if head.slot is not None:
                shown.append(self.planes(*self.slots[head.slot]))
                continue
            head, store = self.prepare(frame)
            self.start()
            assert self.result() == READY
            for n in range(8):
                if head.refresh >> n & 1:
                    self.slots[n] = store, head.size
            if head.shown:
                shown.append(self.planes(store, head.size))
        return shown


@unittest.skipUnless(shutil.which("ffmpeg") and decoder.build(), "Needs a C compiler, FFmpeg and its headers")
class Vp9(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if b"libvpx-vp9" not in ffmpeg("-encoders"):
            raise unittest.SkipTest("FFmpeg has no libvpx")

    def setUp(self):
        self.core = Core(self.enterContext(ExitStack()))

    def check(self, stream, size):
        """Compare all shown frames with those of the ffmpeg program."""
        expected, frames = decoded(stream, *size), self.core.play(stream)
        self.assertEqual(len(frames), len(expected))
        for n, (a, b) in enumerate(zip(frames, expected)):
            self.assertTrue(a == b, f"Frame {n} differs")

    def test_identity(self):
        core = self.core
        words = [struct.unpack_from("<I", core.bus, REGISTERS + 4 * n)[0] for n in (0, 50, 54, 56, 60)]
        self.assertEqual(words[0] >> 16, 0x6732)
        self.assertEqual((words[1] & 0x7FF) + (words[2] >> 14 & 3) * 2048, 3840)
        self.assertNotEqual(words[2] >> 3 & 3, 0)
        self.assertEqual((words[3] & 0xFFF, words[4]), (2160, 0))

    def test_plays_all_sizes(self):
        """Reference frames, partial blocks and several tiles."""
        for width, height, columns, resilient in ((320, 180, 0, 1), (199, 135, 0, 0), (1040, 64, 2, 0)):
            with self.subTest(size=(width, height)):
                self.check(encode(width, height, 12, "-deadline", "realtime", "-cpu-used", "8", "-g", "6",
                                  "-tile-columns", str(columns), "-tile-rows", "1", "-error-resilient", str(resilient)),
                           (width, height))

    def test_hidden_frames_are_stored(self):
        """A hidden frame is written like others. The firmware shows it later."""
        with tempfile.TemporaryDirectory() as work:
            for n in "12":
                stream = encode(320, 176, 30, "-deadline", "good", "-cpu-used", "4", "-auto-alt-ref", "1",
                                "-lag-in-frames", "16", "-b:v", "200k", "-pass", n, "-passlogfile", f"{work}/log")
        hidden = 0
        for n in range(len(stream) - 1, -1, -1):
            for frame in split(stream[n]):
                head = Header(frame, (320, 176))
                if head.slot is None and not head.shown:
                    slot = (head.refresh & -head.refresh).bit_length() - 1
                    stream.insert(n + 1, bytes([0x88 | slot]))
                    hidden += 1
                    unused = frame
        self.assertGreater(hidden, 0)
        self.check(stream, (320, 176))
        # Without a reference slot nobody can ever show it. Clear the eight
        # bits behind the frame flags and the context reset.
        bits = int.from_bytes(unused[:4], "big")
        self.assertEqual(bits >> 24 & 7, 4)
        head, store = self.core.prepare((bits & ~(0xFF << 13)).to_bytes(4, "big") + unused[4:])
        before = self.core.planes(store, head.size)
        self.core.start()
        self.assertEqual((head.refresh, head.shown, self.core.result()), (0, 0, READY))
        self.assertEqual(self.core.planes(store, head.size), before)

    def test_new_stream_of_another_size(self):
        for size in ((320, 180), (640, 360), (176, 144)):
            self.check(encode(*size, 4), size)
            self.core.size = None

    def test_damaged_input_is_an_error(self):
        core = self.core
        key, second = encode(320, 180, 2)
        # Without its reference frames.
        core.size = 320, 180
        core.prepare(second)
        core.start()
        self.assertEqual(core.result(), ERROR)
        core.prepare(key)
        core.start()
        self.assertEqual(core.result(), READY)
        # The marker bit in front of the compressed header has to be clear. No
        # older picture may take the place of the frame.
        head = Header(second, (320, 180))
        at = head.tiles - head.compressed
        core.prepare(second[:at] + bytes([second[at] | 0x80]) + second[at + 1:])
        core.start()
        self.assertEqual(core.result(), ERROR)
        # Wrong places and lengths, another codec and another size.
        for changes in ({"r5": 15 << 28}, {"r6": 1}, {"r3": 12 << 27 | ROWS}, {"r4": 41 << 19 | 23 << 6}):
            head, store = core.prepare(key, **changes)
            before = core.planes(store, head.size)
            core.start()
            self.assertEqual(core.result(), ERROR)
            self.assertEqual(core.planes(store, head.size), before)
        # The registers decide between several headers. One that they
        # contradict still counts when it is the only one.
        core.prepare(key, r14=0, r11=7 << 21)
        core.start()
        self.assertEqual(core.result(), READY)

    def test_bad_guest_pointers_are_refused(self):
        core = self.core
        key, = encode(320, 180, 1)
        for number in ("r169", "r175", "r177"):
            for value in (0x3FFFFFF0, 0xBFFFFFF0, 0xFFFFFFF0, 0x70000000):
                core.prepare(key, **{number: value})
                core.start()
                self.assertEqual(core.result(), ERROR)
        for length in (0xFFFFFFFF, 0x10000000, 0):
            core.prepare(key, r6=length)
            core.start()
            self.assertEqual(core.result(), ERROR)
        # Rows of more than 8192 bytes.
        core.prepare(encode(8208, 64, 1)[0])
        core.start()
        self.assertEqual(core.result(), ERROR)
        core.size = None
        # Nothing lies before the first bytes of a bank.
        for at in (0x80000000, 0x9FFFF000):
            head, store = core.prepare(key, at)
            core.start()
            self.assertEqual(core.result(), READY)
            self.assertEqual(core.planes(store, head.size), decoded([key], 320, 180)[0])

    def test_memory_guard(self):
        """The chip reads nothing in front of the tiles, so closed memory there is no fault."""
        core = self.core
        key, = encode(320, 180, 1)
        tiles = STREAM + Header(key).tiles
        report = lambda: sx7a_pman.read(core.video_fd).rows

        def close(first, last):
            store_words(core.bus, GUARD + 0x100, first, last, 0, 0x11111)

        close(STREAM - 0x100000, STREAM - 1)
        head, store = core.prepare(key, STREAM)
        core.start()
        self.assertEqual(core.result(), READY)
        self.assertEqual(core.planes(store, head.size), decoded([key], 320, 180)[0])
        self.assertFalse(report())
        # The tiles themselves are read by the chip.
        close(tiles & ~0xFFF, tiles | 0xFFF)
        core.prepare(key, STREAM)
        core.start()
        self.assertEqual(core.result(), ERROR)
        self.assertTrue(report())

    def test_abandoned_frames(self):
        """Several starts in a row. Only the last one gets an answer.

        Some of the others may have been decoded before they were given up,
        so all frames are key frames, which need no reference.
        """
        core = self.core
        stream = encode(1280, 720, 3, "-g", "1")
        for frame in stream:
            for _ in range(5):
                head, store = core.prepare(frame, STREAM)
                core.start()
            self.assertEqual(core.result(), READY)
        self.assertEqual(core.planes(store, head.size), decoded(stream, 1280, 720)[2])

    def test_rows_can_be_off(self):
        core = self.core
        key, = encode(320, 180, 1)
        head, store = core.prepare(key, r3=VP9)
        core.start()
        self.assertEqual(core.result(), READY)
        self.assertEqual(core.planes(store, head.size), bytes(320 * 180 * 3 // 2))

    def test_shows_the_scanned_frame(self):
        core = self.core
        stream = encode(200, 120, 3)
        expected = decoded(stream, 200, 120)
        core.play(stream)
        for n, frame in enumerate(expected):
            _, width, height, pixels = core.scan(LUMA + n * STORE)
            self.assertEqual((width, height), (200, 120))
            for x, y in ((0, 0), (101, 60), (199, 119)):
                luma, chroma = frame[y * 200 + x], 200 * 120 + y // 2 * 200 + (x & ~1)
                value = 1192 * (luma - 16) + 512
                cb, cr = frame[chroma] - 128, frame[chroma + 1] - 128
                colors = value + 2066 * cb, value - 401 * cb - 832 * cr, value + 1634 * cr
                self.assertEqual([*pixels[(y * 200 + x) * 4:][:3]], [min(255, max(0, v >> 10)) for v in colors])


if __name__ == "__main__":
    unittest.main()
