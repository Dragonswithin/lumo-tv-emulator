# SPDX-License-Identifier: GPL-2.0-or-later
"""Drive the HEVC decoder of the decoder process as the AV firmware does.

The test lays out shared memory in the stock firmware's order: pointers in
the processor's own memory, a task database, its interface block and the
queues. It then plays lossless synthetic streams of a moving gradient, so
every sample of every frame can be compared, in eight and in ten bits. It
needs a C compiler and FFmpeg with its development files and libx265.
Otherwise the tests are skipped, because the decoder is optional.
"""

from contextlib import ExitStack
import shutil
import struct
import subprocess
import time
import unittest

from sim import decoder
from tests.test_decoder import COMMANDS, Firmware, demultiplex, packet, store_words

RUNS, EVENTS = 12, 13  # words at AVD_PAGE, hardware/lumo-vdsp.h
MEMORY = 0x01034000  # the processor's memory in the register file
TABLE, BEAT, MESSAGES = 0x0DC00000, 0x0DC00200, 0x0DC00300
BASE = 0x0DC10004  # first task's database
INTERFACE = BASE + 0x655C
QUEUES = INTERFACE + 0x1000
TIMES, TIME_COUNT = 0x0DC30000, 64
INPUT, INPUT_SIZE = 0x10A00000, 1 << 18
LUMA, CHROMA = 0x12380000, 0x81600000
OPEN, MODE, STOP, START, NONE = 0, 1, 2, 3, 0xFF
DONE, PICTURE, END = 0x8001, 0x8002, 0x8006
WIDTH, HEIGHT, PITCH = 200, 136, 512
FREE, QUEUED, TAKEN = 0, 1, 3
UNDATED = 0xFFFFFFFF  # other times count at 45 kHz, in the queue and in a picture


def gradient(frames, width=WIDTH, height=HEIGHT, depth=8):
    """Return frames of planar 4:2:0 samples, each as (luma, cb, cr) rows."""
    top = (1 << depth) - 1

    def plane(w, h, a, b, c):
        return [[(a * x + b * y + c) & top for x in range(w)] for y in range(h)]

    return [(plane(width, height, 3, 5, 17 * n), plane(width // 2, height // 2, 7, 1, 29 * n),
             plane(width // 2, height // 2, 1, 11, 31 * n + 9)) for n in range(frames)]


def encode(frames, *params, depth=8, form="mpegts", rate="25"):
    """Code the frames without loss."""
    width, height = len(frames[0][0][0]), len(frames[0][0])
    size = "B" if depth == 8 else "H"
    raw = b"".join(struct.pack(f"<{len(row)}{size}", *row) for frame in frames for plane in frame for row in plane)
    return subprocess.check_output(
        ["ffmpeg", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "yuv420p" if depth == 8 else "yuv420p10le",
         "-s", f"{width}x{height}", "-r", rate, "-i", "pipe:0", "-c:v", "libx265", "-x265-params",
         ":".join(("lossless=1", "log-level=none", *params)), "-f", form, "pipe:1"], input=raw, timeout=60)


def store_row(samples, depth):
    """One row as the decoder stores it: bytes, or ten-bit samples without gaps."""
    if depth == 8:
        return bytes(samples)
    samples = samples + [0] * (-len(samples) % 4)
    return sum(value << 10 * n for n, value in enumerate(samples)).to_bytes(len(samples) * 5 // 4, "little")


class Core(Firmware):
    """The AV firmware's part for the first task."""

    def ram_words(self, address, *values, count=1):
        at = address - 0x20000000 if address >= 0x80000000 else address
        if values:
            store_words(self.ram, at, *values)
            return None
        words = struct.unpack_from(f"<{count}I", self.ram, at)
        return words[0] if count == 1 else words

    def pointer(self, at, value):
        store_words(self.bus, MEMORY + at, value & 0xFFFF, value >> 16)

    def release(self, run=True):
        """Take the processor out of reset, or put it back."""
        if (self.word(RUNS) & 1) != run:
            self.bump(RUNS)
            self.bump(COMMANDS)

    def boot(self, task=0):
        """Reset the processor, then lay out its shared memory from scratch."""
        self.pointer(0x800, 0)
        self.pointer(0x808, BEAT)
        self.release(False)
        self.release()
        # The second beat proves that the decoder has seen the reset.
        for _ in range(2):
            before = self.ram_words(BEAT)
            self.wait(lambda: self.ram_words(BEAT) != before)
        self.ram_words(MESSAGES, *(MESSAGES + n for n in (0x100, 0x100, 0x100, 0x300)))
        self.ram_words(TABLE, 0x24, *[0] * 6)
        self.pointer(0x840, MESSAGES)
        self.pointer(0x800, TABLE)
        self.task = task

    def open(self, regions=((LUMA, 1 << 20), (0, 0), (CHROMA, 1 << 20), (0, 0)), unit=PITCH):
        """Prepare the memory in the firmware's order, then send the first command."""
        self.ram_words(BASE, *[0] * 0x1957)
        self.ram_words(INTERFACE, *[0] * 0x2D)
        self.ram_words(BASE + 0x48, INTERFACE)
        self.ram_words(INTERFACE, NONE)
        self.ram_words(TABLE + 4 + 12 * self.task, BASE)
        for n, (start, size) in enumerate(regions):
            self.ram_words(INTERFACE + 0x24 + 12 * n, start, size, unit | 0x20 << 16)
        self.ram_words(INTERFACE + 0x54, INTERFACE + 0x100, 0x200000)
        self.ram_words(BASE + 0x4C, QUEUES)
        self.ram_words(QUEUES, 0, 0, INPUT, INPUT + INPUT_SIZE)
        self.ram_words(BASE + 0x5C, QUEUES + 0x10)
        self.ram_words(QUEUES + 0x10, 0, 0, TIMES, TIMES + 8 * TIME_COUNT)
        self.ram_words(BASE + 0x64, QUEUES + 0x20, 4, 0, 0)
        self.ram_words(BASE + 0x7C, QUEUES + 0x80, 65, 0, 0)
        self.ram_words(INTERFACE + 0x60, 4, 2)
        self.clear()
        self.order(OPEN, 0)
        self.order(MODE, 2)

    def clear(self):
        self.sent = self.dated = 0

    def message(self):
        write, read, start, end = self.ram_words(MESSAGES, count=4)
        if read == write:
            return None
        word = self.ram_words(read)
        self.ram_words(MESSAGES + 4, start if read + 4 >= end else read + 4)
        assert word >> 24 == 12 * self.task + 4 and not word >> 16 & 255
        return word & 0xFFFF

    def order(self, op, status):
        """Send a command and return the pictures announced before its answer."""
        assert self.ram_words(INTERFACE) == NONE
        self.ram_words(INTERFACE, op)
        pictures = []
        while (kind := self.wait(self.message)) != DONE:
            assert kind == PICTURE
            pictures.append(self.take())
        assert self.ram_words(INTERFACE, count=2) == (NONE, status)
        if op == STOP:
            for n in range(64):
                self.ram_words(BASE + 0x55C + 0x180 * n + 0xC4, FREE)
            self.ram_words(QUEUES + 0x10, 0, 0)
            self.ram_words(QUEUES + 4, self.ram_words(QUEUES))
            self.clear()
        return pictures

    def take(self):
        """Pop the display queue. Returns the descriptor's number and words."""
        base, size, read, write = self.ram_words(BASE + 0x7C, count=4)
        assert read != write
        at = self.ram_words(base + 4 * read)
        self.ram_words(BASE + 0x84, (read + 1) % size)
        number, rest = divmod(at - BASE - 0x55C, 0x180)
        assert not rest and self.ram_words(at + 0xC4) == QUEUED
        self.ram_words(at + 0xC4, TAKEN)
        return number, self.ram_words(at, count=0x60)

    def free(self, number):
        self.ram_words(BASE + 0x55C + 0x180 * number + 0xC4, FREE)

    def feed(self, data, stamp=None):
        """Append bytes to the ring, dated in units of 1/45000 s."""
        if stamp is not None:
            write = self.wait(lambda: self.time_space())[0]
            self.ram_words(TIMES + 8 * write, self.sent, stamp)
            self.ram_words(QUEUES + 0x10, (write + 1) % TIME_COUNT)
        self.sent += len(data)
        while data:
            write, room = self.wait(self.room)
            part = min(room, INPUT_SIZE - write, len(data))
            self.ram[INPUT + write:INPUT + write + part] = data[:part]
            self.ram_words(QUEUES, (write + part) % INPUT_SIZE)
            data = data[part:]

    def room(self):
        write, read = self.ram_words(QUEUES, count=2)
        return (read - write - 1) % INPUT_SIZE and (write, (read - write - 1) % INPUT_SIZE)

    def time_space(self):
        write, read = self.ram_words(QUEUES + 0x10, count=2)
        return (write + 1) % TIME_COUNT != read and (write,)

    def mark(self, *kinds, at=None):
        for kind in kinds:
            write = self.ram_words(BASE + 0x70)
            self.ram_words(self.ram_words(BASE + 0x64) + 0x14 * write, kind, self.sent if at is None else at)
            self.ram_words(BASE + 0x70, (write + 1) % 4)

    def finish(self):
        self.mark(0x10, 0x16)

    def play(self, keep=0):
        """Return all pictures up to the end of the stream with their samples.

        A store is copied when it is given back, after keep more pictures.
        """
        pictures, held = [], []
        while (kind := self.wait(self.message)) != END or held:
            if kind == END:
                keep = -1
            else:
                assert kind == PICTURE
                held.append(self.take())
            while len(held) > max(keep, 0):
                number, words = held.pop(0)
                pictures.append((number, words, self.planes(words)))
                self.free(number)
            if kind == END:
                break
        return pictures

    def planes(self, words):
        """Copy the stored rows of luma and CbCr."""
        width, height, form = words[7], words[8], words[40]
        row = width if form == 0x300 else (width + 3) // 4 * 5
        result = []
        for address, stride, rows in ((words[1], words[2], height), (words[3], words[4], height // 2)):
            at = address - 0x20000000 if address >= 0x80000000 else address
            result.append([self.ram[at + y * stride:at + y * stride + row] for y in range(rows)])
        return result


def expected(frame, depth):
    luma, cb, cr = frame
    mixed = [[value for pair in zip(*rows) for value in pair] for rows in zip(cb, cr)]
    return [[store_row(row, depth) for row in plane] for plane in (luma, mixed)]


@unittest.skipUnless(shutil.which("ffmpeg") and decoder.build(), "Needs a C compiler, FFmpeg and its headers")
class Hevc(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if b"libx265" not in subprocess.check_output(["ffmpeg", "-loglevel", "error", "-encoders"]):
            raise unittest.SkipTest("FFmpeg has no libx265")

    def setUp(self):
        self.core = Core(self.enterContext(ExitStack()))
        self.core.boot()

    def check(self, frames, pictures, depth=8, times=None):
        self.assertEqual(len(pictures), len(frames))
        for n, (frame, (number, words, planes)) in enumerate(zip(frames, pictures)):
            with self.subTest(frame=n):
                self.assertEqual(planes, expected(frame, depth))
                self.assertEqual(words[7:9], (len(frame[0][0]), len(frame[0])))
                self.assertEqual(words[13:15], words[7:9])
                self.assertEqual(words[31:33], (1, 1))
                self.assertEqual(words[33], 0x020202)
                self.assertEqual(words[40], 0x300 if depth == 8 else 0x700)
                self.assertGreater(words[44], 0)
                self.assertEqual((words[67], words[74]), (0xFFFF, 0xFFFF))
                # The firmware keeps a record of its own behind the rows.
                rows = words[8] + 63 & ~63
                self.assertEqual(words[61], words[1] + words[2] * rows)
                self.assertEqual(words[34:36], (UNDATED if times is None else times[n], 0))

    def test_reorders_dates_and_ends(self):
        core = self.core
        for depth in (8, 10):
            frames = gradient(12, depth=depth)
            pairs = demultiplex(encode(frames, "bframes=2", "b-adapt=0", "keyint=6", "min-keyint=6", "scenecut=0",
                                       depth=depth))
            times, types = sorted(stamp for stamp, _ in pairs), {}
            for n, (stamp, _) in enumerate(pairs):
                late = stamp < max(times[:1] + [earlier for earlier, _ in pairs[:n]])
                types[stamp] = 3 if late else 1 if stamp in times[::6] else 2
            self.assertEqual(set(types.values()), {1, 2, 3})
            core.open()
            core.order(START, 3)
            # FFmpeg's times have 90 kHz and are cut to 45 kHz. The packets
            # are cut behind the first zero of each start code.
            for stamp, data in pairs:
                core.feed(data[:1])
                core.feed(data[1:], stamp // 2 | 1 << 31)
            core.finish()
            pictures = core.play()
            with self.subTest(depth=depth):
                self.check(frames, pictures, depth, [stamp // 2 | 1 << 31 for stamp in times])
                self.assertEqual([words[41] >> 1 for _, words, _ in pictures], [types[stamp] for stamp in times])
                self.assertEqual({(words[39], words[62]) for _, words, _ in pictures}, {(25, 1 << 16)})
                self.assertEqual({words[2] for _, words, _ in pictures}, {PITCH})
            core.order(STOP, 2)

    def test_stream_without_times(self):
        core = self.core
        frames = gradient(5)
        core.open()
        core.order(START, 3)
        core.feed(encode(frames, "no-vui-timing-info=1", form="hevc"))
        core.finish()
        pictures = core.play()
        self.check(frames, pictures)
        self.assertEqual({(words[39], words[62]) for _, words, _ in pictures}, {(0xFFFFFFFF, 0)})

    def test_last_picture_waits_for_what_follows(self):
        """Its bytes stay in the queue until more arrives or the stream is drained."""
        core = self.core
        frames = gradient(4)
        stream = encode(frames, "bframes=0", "info=0", form="hevc")
        core.open()
        core.order(START, 3)
        core.feed(stream)
        last = stream.rindex(b"\0\0\1")
        core.wait(lambda: core.ram_words(QUEUES + 4) == last)
        core.feed(b"\0\0")  # not yet a start code
        time.sleep(0.05)
        self.assertEqual(core.ram_words(QUEUES + 4), last)
        core.finish()
        self.check(frames, core.play())
        self.assertEqual(core.ram_words(QUEUES + 4), len(stream) + 2)

    def test_pitch_is_rounded_up(self):
        core = self.core
        frames = gradient(2)
        stream = encode(frames, form="hevc")
        for unit, pitch in ((128, 256), (96, 512), (0, 256), (0x1800, 0x1800)):
            core.open(((LUMA, 1 << 22), (0, 0), (CHROMA, 1 << 21), (0, 0)), unit=unit)
            core.order(START, 3)
            core.feed(stream)
            core.finish()
            pictures = core.play()
            self.check(frames, pictures)
            self.assertEqual({(words[2], words[4]) for _, words, _ in pictures}, {(pitch, pitch)})
            core.order(STOP, 2)

    def test_light_of_hdr10(self):
        """What the stream says about its brightness reaches the picture's record, or a mark that it says nothing."""
        core = self.core
        light = ("master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(40000000,50)", "max-cll=2500,400")
        for params, words in ((light, (34500 << 16 | 13250, 3000 << 16 | 7500, 16000 << 16 | 34000, 16450 << 16 | 15635,
                                       40000000, 50, 400 << 16 | 2500)), ((), (0xFFFF, 0, 0, 0, 0, 0, 0))):
            core.open()
            core.order(START, 3)
            core.feed(encode(gradient(2, depth=10), *params, depth=10, form="hevc"))
            core.finish()
            records = [picture[1] for picture in core.play()]
            self.assertEqual(len(records), 2)
            for record in records:
                self.assertEqual(record[0x10C // 4:0x128 // 4], words)
            core.order(STOP, 2)

    def test_input_that_arrives_in_pieces(self):
        """The queue runs dry inside start codes. A time belongs to the first unit behind its byte."""
        core = self.core
        frames = gradient(4)
        pairs = demultiplex(encode(frames, "bframes=0", "keyint=1"))
        stream = b"".join(data for _, data in pairs)
        core.open()
        core.order(START, 3)
        for at in range(0, 90):
            core.feed(stream[at:at + 1], 5 if at == 0 else None)
            time.sleep(.0005)
        second = len(pairs[0][1])
        core.feed(stream[90:second - 7])
        core.feed(stream[second - 7:second + 50], 6)
        core.feed(stream[second + 50:])
        core.finish()
        pictures = core.play()
        self.check(frames[:1], pictures[:1], times=[5])
        self.check(frames[1:2], pictures[1:2], times=[6])
        self.check(frames[2:], pictures[2:])

    def test_packets_carry_their_times(self):
        """PES packets from the transport processor, with nothing in the time stamp queue. Their times have 90 kHz."""
        core = self.core
        frames = gradient(12)
        pairs = demultiplex(encode(frames, "bframes=2", "b-adapt=0", "keyint=6", "min-keyint=6", "scenecut=0"))
        times = sorted(time for time, _ in pairs)
        self.assertNotEqual([time for time, _ in pairs], times)
        high = 1 << 32
        core.open()
        for sized in (False, True):
            packets = [packet(time | high, data, sized, stuffing=n) for n, (time, data) in enumerate(pairs)]
            second = len(packets[0])
            # The first packet, or the second one's header, ends the ring.
            for start in (0, INPUT_SIZE - 2, INPUT_SIZE - 11, INPUT_SIZE - second - 3, INPUT_SIZE - second - 13):
                with self.subTest(sized=sized, start=start):
                    core.ram_words(QUEUES, start, start)
                    core.order(START, 3)
                    # Filler between packets that say where they end.
                    core.feed((b"\xff" * 9 if sized else b"").join(packets))
                    core.finish()
                    self.check(frames, core.play(), times=[(time | high) // 2 for time in times])
                    core.order(STOP, 2)

    def test_packets_that_arrive_in_pieces(self):
        """The queue runs dry inside packet headers, and a packet can end inside a picture."""
        core = self.core
        frames = gradient(6)
        pairs = demultiplex(encode(frames, "bframes=0", "keyint=1"))
        stream, starts = b"".join(data for _, data in pairs), {}
        for stamp, data in pairs:
            starts[sum(len(other) for time, other in pairs if time < stamp)] = stamp
        cut, packets, dated = b"\0\0\1\xe0\0\0\x80", [], set()
        for n, at in enumerate(range(0, len(stream), 6000)):
            stamp = starts.get(min((start for start in starts if at <= start < at + 6000), default=None))
            dated.add(stamp)
            packets.append(packet(stamp, stream[at:at + 6000], stuffing=250 if n % 2 else 0))
        times = [stamp // 2 if stamp in dated else UNDATED for stamp in starts.values()]
        self.assertGreater(len(packets), 2 * len(frames))
        core.open()
        core.order(START, 3)
        core.feed(cut)
        time.sleep(.01)
        core.order(STOP, 2)
        # The header that the stop cut short is gone, and so is one at the end.
        core.order(START, 3)
        for _ in range(2):
            for data in packets:
                size = 9 + data[8]
                for at in range(0, size, size // 5 + 1):
                    core.feed(data[at:min(at + size // 5 + 1, size)])
                    time.sleep(.003)
                core.feed(data[size:])
            core.feed(cut)
            core.finish()
            self.check(frames, core.play(), times=times)
        # A long header waits in front of a full piece of input.
        core.feed(packets[1][:255])
        time.sleep(.01)
        core.feed(packets[1][255:] + b"".join(packets[2:]) * 2)
        core.finish()
        core.play()

    def test_waits_for_a_free_store(self):
        """Two regions of three and one stores hold four frames."""
        core = self.core
        frames = gradient(9)
        luma, chroma = PITCH * 192 + 2048, PITCH * 96
        core.open(((LUMA, 3 * luma + 100), (LUMA + 0x1000000, luma),
                   (CHROMA, 2 * chroma), (CHROMA + 0x1000000, 1 << 20)))
        core.order(START, 3)
        core.feed(encode(frames, form="hevc"))
        core.finish()
        for _ in range(4):
            self.assertEqual(core.wait(core.message), PICTURE)
        time.sleep(.05)
        self.assertIsNone(core.message())
        first = [core.take() for _ in range(4)]
        self.assertEqual([words[1] for _, words in first], [LUMA + n * luma for n in range(3)] + [LUMA + 0x1000000])
        self.assertEqual([words[3] for _, words in first],
                         [CHROMA, CHROMA + chroma, CHROMA + 0x1000000, CHROMA + 0x1000000 + chroma])
        pictures = [(number, words, core.planes(words)) for number, words in first]
        core.free(first[2][0])
        self.assertEqual(core.wait(core.message), PICTURE)
        number, words = core.take()
        self.assertEqual((number, words[1]), (first[2][0], first[2][1][1]))
        pictures.append((number, words, core.planes(words)))
        for number in range(4):
            core.free(number)
        self.check(frames, pictures + core.play())

    def test_holds_no_more_than_the_firmware_allows(self):
        """Sixteen references, the pictures for display and the extra ones."""
        core = self.core
        core.open(((LUMA, 1 << 24), (0, 0), (CHROMA, 1 << 24), (0, 0)))
        core.ram_words(INTERFACE + 0x60, 0x20001, 2)
        core.order(START, 3)
        core.feed(encode(gradient(24, 64, 64), form="hevc"))
        for _ in range(19):
            self.assertEqual(core.wait(core.message), PICTURE)
        time.sleep(.05)
        self.assertIsNone(core.message())

    def test_waits_for_the_display_queue(self):
        core = self.core
        frames = gradient(6)
        core.open()
        core.ram_words(BASE + 0x80, 3)
        core.order(START, 3)
        core.feed(encode(frames, form="hevc"))
        core.finish()
        for _ in range(2):
            self.assertEqual(core.wait(core.message), PICTURE)
        time.sleep(.05)
        self.assertIsNone(core.message())
        pictures = [(number, words, core.planes(words)) for number, words in (core.take(), core.take())]
        self.check(frames, pictures + core.play())

    def test_stops_in_the_middle(self):
        """A new stream starts clean, whatever the old one left behind."""
        core = self.core
        frames = gradient(8)
        stream = encode(frames, form="hevc")
        core.open(((LUMA, 2 * (PITCH * 192 + 2048)), (0, 0), (CHROMA, 1 << 20), (0, 0)))
        for keep in (0, 2):
            # Two stores hold back most of the frames and any marks.
            core.order(START, 3)
            core.feed(stream)
            if keep:
                core.finish()
            for _ in range(keep):
                self.assertEqual(core.wait(core.message), PICTURE)
                core.take()
            self.assertLessEqual(len(core.order(STOP, 2)), 2 - keep)
            time.sleep(.02)
            self.assertIsNone(core.message())
        # The input pauses longer than an empty queue takes to mean the end.
        core.order(START, 3)
        core.feed(stream[:200])
        time.sleep(.15)
        self.assertIsNone(core.message())
        core.feed(stream[200:])
        time.sleep(.05)
        # The mark can count bytes from before the stop.
        core.mark(0x10, 0x16, at=core.sent + 5000)
        self.check(frames, core.play())
        # More input after the end is a stream of its own.
        core.feed(stream)
        core.finish()
        self.check(frames, core.play())

    def test_changes_resolution(self):
        """Larger stores must not reach into frames that are still on screen."""
        core = self.core
        small, large = gradient(6), gradient(6, 320, 200)
        core.open(((LUMA, 800000), (0, 0), (CHROMA, 400000), (0, 0)))
        core.order(START, 3)
        core.feed(encode(small, form="hevc") + encode(large, form="hevc") + encode(small, form="hevc"))
        core.finish()
        pictures = core.play(keep=2)
        self.check(small, pictures[:6])
        self.check(large, pictures[6:12])
        self.check(small, pictures[12:])

    def test_shows_the_scanned_frame(self):
        core = self.core
        for depth in (8, 10):
            frames = gradient(3, depth=depth)
            core.open()
            core.order(START, 3)
            core.feed(encode(frames, depth=depth, form="hevc"))
            core.finish()
            for frame, (_, words, _) in zip(frames, core.play(keep=2)):
                # The firmware crops both sides by moving the address.
                for columns in (0, 32):
                    _, width, height, pixels = core.scan(words[1] + columns * (4 if depth == 8 else 5) // 4)
                    self.assertEqual((width, height), (WIDTH - 2 * columns, HEIGHT))
                    for x, y in ((0, 0), (7, 3), (width - 1, HEIGHT - 1)):
                        at, column = (y * width + x) * 4, columns + x
                        luma = frame[0][y][column] >> depth - 8
                        cb, cr = (plane[y // 2][column // 2] >> depth - 8 for plane in frame[1:])
                        value = 1192 * (luma - 16) + 512
                        colors = (value + 2066 * (cb - 128), value - 401 * (cb - 128) - 832 * (cr - 128),
                                  value + 1634 * (cr - 128))
                        self.assertEqual([*pixels[at:at + 3]], [min(255, max(0, v >> 10)) for v in colors])
            self.assertEqual(core.scan(LUMA + (1 << 20))[1:], (0, 0, b""))
            core.order(STOP, 2)

    def test_reset_and_heartbeat(self):
        core = self.core
        before = core.ram_words(BEAT)
        core.wait(lambda: core.ram_words(BEAT) != before)
        core.open()
        core.order(START, 3)
        events = core.word(EVENTS)
        core.release(False)

        def quiet():
            before = core.ram_words(BEAT)
            time.sleep(.1)
            return core.ram_words(BEAT) == before

        core.wait(quiet)
        core.ram_words(INTERFACE, STOP)
        self.assertTrue(quiet())
        self.assertEqual((core.ram_words(INTERFACE), core.word(EVENTS)), (STOP, events))
        # The second task answers under its own number.
        core.boot(task=1)
        core.ram_words(TABLE + 4, 0)
        core.open()
        core.order(START, 3)
        frames = gradient(2)
        core.feed(encode(frames, form="hevc"))
        core.finish()
        self.check(frames, core.play())

    def test_cleared_memory_is_no_command(self):
        """The firmware clears a database before it uses it again."""
        core = self.core
        core.open()
        core.ram_words(BASE + 0x48, 0)
        core.ram_words(INTERFACE, OPEN)
        time.sleep(.02)
        self.assertIsNone(core.message())
        core.ram_words(INTERFACE + 0x54, 0)
        core.ram_words(BASE + 0x48, INTERFACE)
        time.sleep(.02)
        self.assertIsNone(core.message())
        core.ram_words(INTERFACE + 0x54, INTERFACE + 0x100)
        self.assertEqual(core.wait(core.message), DONE)

    def test_bad_guest_pointers_are_refused(self):
        core = self.core
        stream = encode(gradient(3), form="hevc")
        bad = (0, 3, 0x3FFFFFFC, 0xBFFFFFFE, 0xFFFFFFFC)
        for at in (0x4C, 0x5C, 0x64, 0x68, 0x6C, 0x7C, 0x80, 0x84, 0x88):
            for value in bad:
                core.open()
                core.order(START, 3)
                core.feed(stream, 1)
                core.finish()
                core.ram_words(BASE + at, value)
                time.sleep(.004)
                core.boot()
        for words in ((0xFFFFFF00, 0, INPUT, INPUT + INPUT_SIZE), (5, 0, 0xFFFFF000, 0xFFFFFFFF), (0, 9, INPUT, 0)):
            core.open()
            core.order(START, 3)
            core.ram_words(QUEUES, *words)
            core.ram_words(QUEUES + 0x10, *words)
            time.sleep(.004)
            core.boot()
        # No region can hold a frame. The stream still ends.
        for region in ((0, 0), (0x3FFFF000, 1 << 24), (0xFFFF0000, 0xFFFF), (LUMA, 4096)):
            core.open((region, (0, 0), (CHROMA, 1 << 20), (0, 0)))
            core.order(START, 3)
            core.feed(stream)
            core.finish()
            self.assertEqual(core.play(), [])
            core.boot()
        for at in (0x800, 0x808, 0x840):
            for value in bad:
                core.pointer(at, value)
                time.sleep(.004)
        self.assertIsNone(core.proc.poll())


if __name__ == "__main__":
    unittest.main()
