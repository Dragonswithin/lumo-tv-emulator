# SPDX-License-Identifier: GPL-2.0-or-later
"""Drive the stream decoder process as the AV firmware does.

The test plays the firmware's part over the same shared files that the
emulator uses: boot words, rings, stream tables and frame stores, and the
demultiplexer's input descriptors in the register file. Streams are flat
synthetic frames, one luma level each, so the level names the frame. Some
arrive in PES packets with time stamps, cut in ways that a broadcast or a
damaged file can produce. Others change the picture size, go on elsewhere
after a flush, or hold pictures that cannot be decoded, as a live channel
does. VP8 has heads in front of its pictures (hardware/avd-vp8.h). Needs a C compiler, FFmpeg and its development files. Otherwise the
tests are skipped, because the decoder is optional.
"""

from contextlib import ExitStack
import ctypes
import mmap
import platform
import shutil
import struct
import subprocess
import time
import unittest

from sim import decoder, isolated, media, process, profile, readback, sx7a_ledger

PAGE = 0x8000  # hardware/lumo-avd.h
READY, EPOCH, BASE, COMMANDS, EVENTS = range(5)
SCAN = 8  # sequence, luma, chroma, blank
FIELD = 17  # field, luma of the three fields shown before
BLOCK = 0x0DB00000
INPUT, INPUT_SIZE = 0x10A00000, 1 << 20  # above 256 MiB, as the ARM driver places it
DESCRIPTORS, WINDOW = 0x05093C74, 0x05080000  # in the register file, and the decoder's origin
STORES = 0x48000000  # AV address of upper RAM
STORES_FILE = STORES - 0x30000000
WIDTH, HEIGHT, PITCH = 320, 176, 384
SMALL = 256, 144  # another picture size for the same pitch
MPEG2_ROWS = HEIGHT + 31 & ~31
START, PARSE, DECODE, STOP, ABORT, RESET, RELEASE, ATTACH = 16, 1, 5, 17, 18, 19, 21, 22
INTRA, ANY, REFERENCE = 1, 3, 4  # pictures that a decode command accepts
I, P, B = 1, 2, 3  # what the decoder calls its pictures, MPEG's coding types
BOOTED, SEQUENCE, PICTURE, DECODED, LOW, RESIZED, MEMORY, SHOW, CLEARED, STARTED, STOPPED, ABORTED = (
    1, 2, 3, 4, 5, 11, 14, 17, 19, 24, 25, 26)
END = 1 << 31
LAST_UNIT = b"\0\0\0\1\x0b" + bytes(59)  # what the firmware feeds when an H.264 stream is over
PES = 1 << 29
SLOTS, SLOT = 0x0D900000, 0x1000  # user data buffer, one slot per frame store
FUTEX = {"x86_64": 202, "aarch64": 98}.get(platform.machine())  # system call, else the decoder's timeout has to do


def level(n):
    return 40 + 6 * n


def encode(codec, frames, *options, form=None, size=(WIDTH, HEIGHT), first=0, rate=25):
    """Return a raw stream. Constant frames survive coding without error."""
    pixels = size[0] * size[1]
    raw = b"".join(bytes([level(n)]) * pixels + bytes([100]) * (pixels // 4) + bytes([150]) * (pixels // 4)
                   for n in range(first, first + frames))
    return subprocess.check_output(
        ["ffmpeg", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", f"{size[0]}x{size[1]}",
         "-r", str(rate), "-i", "pipe:0", "-c:v", codec, *options, "-f",
         form or ("h264" if codec == "libx264" else "mpeg2video"), "pipe:1"], input=raw, timeout=30)


def demultiplex(stream):
    """Return the (time stamp, payload) pairs of a transport stream's video packets."""
    packets = []
    for at in range(0, len(stream), 188):
        packet = stream[at:at + 188]
        if (packet[1] << 8 | packet[2]) & 0x1FFF == 0x100 and packet[3] & 0x10:
            data = packet[5 + packet[4] if packet[3] & 0x20 else 4:]
            if packet[1] & 0x40:
                packets.append(b"")
            packets[-1] += data
    pairs = []
    for packet in packets:
        stamp = packet[9:14]
        time = ((stamp[0] >> 1 & 7) << 30 | stamp[1] << 22 | stamp[2] >> 1 << 15 | stamp[3] << 7 | stamp[4] >> 1)
        pairs.append((time, packet[9 + packet[8]:]))
    return pairs


def head(kind, content, size=(WIDTH, HEIGHT)):
    """Put the sixteen bytes that a VP8 stream needs in front of its content."""
    length = len(content) + 12
    return (b"\0\0\1" + bytes([kind, length >> 16, length >> 8 & 255, 0x4E, length & 255, 0x36, 1])
            + struct.pack(">HBHB", size[0], 0x58, size[1], 0x50) + content)


def begin(size=(WIDTH, HEIGHT)):
    """Begin a VP8 stream. Its content is the head of an IVF file."""
    return head(0x31, struct.pack("<4sHH4sHHIIII", b"DKIF", 0, 32, b"VP80", *size, 30, 1, 0, 0), size)


def pieces(ivf):
    """Return the pictures of an IVF file."""
    found, at = [], 32
    while at < len(ivf):
        length, = struct.unpack_from("<I", ivf, at)
        found.append(ivf[at + 12:at + 12 + length])
        at += 12 + length
    return found


def without_parameters(unit):
    """Drop the sequence and picture parameter sets from an H.264 access unit."""
    parts = unit.split(b"\0\0\1")
    return parts[0] + b"".join(b"\0\0\1" + part for part in parts[1:] if part[0] & 31 not in (7, 8))


def packet(time, payload, sized=False, stuffing=0):
    """Wrap one payload. time may be None. sized fills in the packet length."""
    head = b"" if time is None else bytes([0x21 | time >> 29 & 14, time >> 22 & 255, time >> 14 & 254 | 1,
                                           time >> 7 & 255, time << 1 & 254 | 1])
    head = bytes([0x80, 0 if time is None else 0x80, len(head) + stuffing]) + head + b"\xff" * stuffing
    length = len(head) + len(payload) if sized else 0
    return b"\0\0\1\xe0" + length.to_bytes(2, "big") + head + payload


def store_words(memory, at, *words):
    """Change 32-bit words that the decoder may read at any time.

    struct.pack_into clears the bytes before it fills them, so the decoder
    could see a zero that nobody wrote.
    """
    assert not at % 4
    with memoryview(memory) as raw, raw.cast("I") as view:
        for n, word in enumerate(words, at // 4):
            view[n] = word & 0xFFFFFFFF


class Firmware:
    def __init__(self, stack, *, profile_reads=False):
        ram = stack.enter_context(media.trial_disk("sx7ram", process.RAM_MIB * profile.MIB))
        video = stack.enter_context(media.trial_disk("sx7video", profile.MIB))
        self.video_fd = video
        if profile_reads:
            readback.prepare(video)
        self.ram = mmap.mmap(ram, 0)
        self.video = mmap.mmap(video, 0)
        picture = stack.enter_context(media.trial_disk(decoder.Picture.NAME, decoder.Picture.MIB * profile.MIB))
        self.screen = decoder.Picture(picture)
        bus = stack.enter_context(media.trial_disk("sx7io", process.BUS_MIB * profile.MIB))
        self.bus = mmap.mmap(bus, 0)
        shared = ram, video, picture, bus
        args, keep = stack.enter_context(isolated.sandbox(decoder.build(), {}, [str(fd) for fd in shared]))
        self.proc = process.launch_isolated(stack, args, (*keep, *shared))
        self.wait(lambda: self.word(READY) == 0x31445641)
        self.shown, self.counter = [], 0
        self.busy = self.resized = False  # a decode request runs, a resolution event has come

    def word(self, index):
        return struct.unpack_from("<I", self.video, PAGE + 4 * index)[0]

    def bump(self, index, value=None):
        """Change a word of the page. COMMANDS is the doorbell and wakes the decoder."""
        store_words(self.video, PAGE + 4 * index, self.word(index) + 1 if value is None else value)
        if index == COMMANDS and FUTEX:
            word = ctypes.c_uint32.from_buffer(self.video, PAGE + 4 * index)
            ctypes.CDLL(None).syscall(ctypes.c_long(FUTEX), ctypes.byref(word), 1, 1 << 30, None, None, 0)

    def get(self, offset, count=1):
        words = struct.unpack_from(f"<{count}I", self.ram, BLOCK + offset)
        return words[0] if count == 1 else words

    def put(self, offset, *words):
        store_words(self.ram, BLOCK + offset, *words)

    def input(self, *words, stream=0):
        """Read write, read, start and end of an input ring, or replace the first of them."""
        at = DESCRIPTORS + 0x28 * stream
        store_words(self.bus, at, *words)
        return struct.unpack_from("<4I", self.bus, at)

    def wait(self, ready, seconds=10):
        deadline = time.monotonic() + seconds
        while not (result := ready()):
            if self.proc.poll() is not None:
                raise AssertionError("The decoder stopped")
            if time.monotonic() > deadline:
                raise AssertionError("The decoder did not answer")
            time.sleep(.001)
        return result

    def boot(self):
        """Halt the engine, lay out the shared block as the stock firmware does, then release the engine."""
        before = self.screen.header()[0]
        self.bump(BASE, 0)
        self.bump(EPOCH)
        self.bump(COMMANDS)
        self.wait(lambda: self.screen.header()[0] >= before + 2)  # a halted engine takes the picture away
        self.put(0x08, *(BLOCK + n for n in (0x170, 0x170, 0x170, 0x970)))
        self.put(0x20, *(BLOCK + n for n in (0x970, 0x970, 0x970, 0x1170)))
        self.put(0x38, *[0xFFFFFFFF & ~(1 << SEQUENCE)] * 3)
        self.put(0x44, PITCH, PITCH, PITCH)
        self.put(0x6C, *(DESCRIPTORS - WINDOW + 0x28 * n for n in range(3)))
        for table, at in ((0x78, 0x1350), (0x80, 0x1410)):
            self.put(table, BLOCK + at)
        for n in range(3):
            self.input(INPUT, INPUT, INPUT, INPUT + INPUT_SIZE, stream=n)
            self.put(0xC8 + 0x2C * n, STORES, 6 * self.store_bytes())
            self.put(0x14C + 0xC * n, SLOTS, 6 * SLOT, SLOT)
        self.busy = self.resized = False
        self.bump(BASE, BLOCK)
        self.bump(EPOCH)
        self.bump(COMMANDS)
        self.expect(BOOTED)

    @staticmethod
    def store_bytes(rows=HEIGHT, pitch=PITCH):
        pixels = rows * pitch * 3 // 2
        return (pixels + 2047 & ~2047) + 2048

    def command(self, op, *words, stream=0):
        if op == ATTACH:
            # The stock driver sends the command only then. It reports no error, so the stream just stops.
            if self.busy and not self.resized:
                raise AssertionError("Memory is attached between requests or after a resolution event")
            self.resized = False
        self.busy |= op == DECODE
        self.raw_command(op, *words, stream=stream)

    def raw_command(self, op, *words, stream=0):
        """Write to the ring without enforcing the stock driver's command ordering."""
        write, _, start, end = self.get(0x08, 4)
        for value in (op | len(words) << 16 | stream << 24, *words):
            store_words(self.ram, write, value)
            write = start if write + 4 >= end else write + 4
        self.put(0x08, write)
        self.bump(COMMANDS)

    def publish_scan(self, luma, blank=0, field=(0, 0, 0, 0), period=0):
        """Complete a scan descriptor before the next doorbell."""
        self.bump(SCAN)
        for index, value in enumerate(field, FIELD):
            self.bump(index, value)
        self.bump(FIELD + 4, period)
        self.bump(SCAN + 1, luma)
        self.bump(SCAN + 3, blank)
        self.bump(SCAN)

    def scan(self, luma, blank=0, field=(0, 0, 0, 0), period=0):
        """Select the frame on screen as the scan-out engine does at a field."""
        before = self.screen.header()[0]
        self.publish_scan(luma, blank, field, period)
        self.bump(COMMANDS)
        return self.wait(lambda: self.screen.read(before))

    def message(self):
        write, read, start, end = self.get(0x20, 4)
        if read == write:
            return None
        words = []
        head, = struct.unpack_from("<I", self.ram, read)
        for _ in range((head >> 16 & 255) + 1):
            words.append(*struct.unpack_from("<I", self.ram, read))
            read = start if read + 4 >= end else read + 4
        self.put(0x24, read)
        kind = head & 0xFFFF
        self.resized |= kind == RESIZED
        self.busy &= kind not in (DECODED, ABORTED, CLEARED, STARTED, STOPPED)
        return kind, words[1:]

    def expect(self, event):
        """Return the event's words. Shown frames and low-input notes may come first."""
        while True:
            kind, words = self.wait(self.message)
            if kind == SHOW:
                self.shown.append(words)
            if kind == event:
                return words
            if kind not in (SHOW, LOW):
                raise AssertionError(f"Expected event {event}, got {kind}")

    def feed(self, data):
        """Append to the input ring and maintain the wrap counter in the top bits."""
        pointer = self.input()[0]
        wrap, offset = pointer >> 30, (pointer & 0x3FFFFFFF) - INPUT
        for value in data:
            self.ram[INPUT + offset] = value
            offset += 1
            if offset == INPUT_SIZE:
                offset, wrap = 0, wrap + 1 & 3
        self.input(wrap << 30 | INPUT + offset)

    def attach(self, stores, rows=HEIGHT):
        """The decoder divides the region and reports how many stores it holds."""
        self.put(0xCC, (stores + 1) * self.store_bytes(rows, self.get(0x44)) - 1)
        self.command(ATTACH)
        if self.expect(MEMORY) != [stores | stores << 16]:
            raise AssertionError("Wrong number of frame stores")

    def open(self, format, stores=6, end=False, rows=HEIGHT):
        self.shown.clear()
        self.put(0x50, format | (END if end else 0))
        self.command(START)
        self.expect(STARTED)
        self.command(PARSE)
        self.expect(SEQUENCE)
        self.expect(PICTURE)
        self.attach(stores, rows)

    def picture(self, kind=ANY):
        """Decode one picture. Headers come first unless a parse command reported them."""
        self.command(DECODE, kind)
        return self.decoded()

    def decoded(self):
        """Wait for the picture that was asked for and return its table."""
        while True:
            kind, words = self.wait(self.message)
            if kind == SHOW:
                self.shown.append(words)
            if kind == DECODED:
                return self.get(0x1410, 38)

    def goes_on(self, told=True):
        """Decode one picture, or return False at the end of the stream.

        For H.264 the firmware hears of the end only if CONFIG_END was set at the start.
        Otherwise its request stays open and all it can see is an empty ring.
        """
        self.command(DECODE, ANY)
        while (message := self.wait(self.message))[0] != DECODED and (told or message[0] != LOW):
            if message[0] == SHOW:
                self.shown.append(message[1])
        reported = message[0] == DECODED and self.get(0x1420) == 0x666
        if reported and not told:
            raise AssertionError("The end was reported")
        return message[0] == DECODED and not reported

    def quiet(self, *kinds):
        """Expect that nothing happens now but messages of these kinds."""
        time.sleep(.02)
        while message := self.message():
            if message[0] not in kinds:
                raise AssertionError(f"Got event {message[0]}")

    def seek(self, data):
        """Flush the stream and go on with this input, as the firmware does."""
        self.command(ABORT)
        self.expect(ABORTED)
        self.command(RESET)
        self.expect(CLEARED)
        self.input(INPUT, INPUT)  # the driver starts the ring over, a moment after the answer
        self.shown.clear()
        self.feed(data)

    def slot(self, frame):
        """Return the user data size and the time stamp from a frame's slot."""
        size, low, high = (struct.unpack_from("<I", self.ram, frame[5] + at)[0] for at in (8, 16, 20))
        return size, high << 32 | low

    def sample(self, frame, x, y):
        store, luma, chroma = frame[:3]
        base = luma - 0x30000000

        def at(plane, x, y):
            if (self.get(0x50) & 255) in (1, 11):
                return self.ram[plane + y * self.get(0x44) + x]
            return self.ram[plane + (y // 4) * PITCH * 4 + (x // 4) * 16 + (y % 4) * 4 + x % 4]

        return tuple(at(*where) for where in ((base, x, y), (base + chroma, x & ~1, y // 2),
                                              (base + chroma, x | 1, y // 2)))


@unittest.skipUnless(shutil.which("ffmpeg") and decoder.build(), "Needs a C compiler, FFmpeg and its headers")
class Decoder(unittest.TestCase):
    def setUp(self):
        self.fw = Firmware(self.enterContext(ExitStack()))
        self.fw.boot()

    def play(self, format, stream, frames, rows=HEIGHT, times=None):
        """Decode to the end and check order, pixels, input accounting and reuse of stores.

        times lists what the slots must hold, for a packetized stream.
        """
        fw = self.fw
        fw.feed(stream)
        fw.open(format, end=True, rows=rows)
        pictures, levels, slots = [], [], []
        while True:
            info = fw.picture()
            for frame in fw.shown:
                luma, *chroma = fw.sample(frame, WIDTH - 1, HEIGHT - 1)
                self.assertEqual(chroma, [100, 150])
                self.assertEqual(fw.sample(frame, 5, 7)[0], luma)
                levels.append(luma)
                if times is None:
                    self.assertEqual(frame[5], 0)
                else:
                    self.assertEqual(frame[5], SLOTS + frame[0] * SLOT)
                    slots.append(fw.slot(frame))
                fw.command(RELEASE, *frame[:3])
            fw.shown.clear()
            if info[4] == 0x666:
                break
            pictures.append(info)
        self.assertEqual(levels, [level(n) for n in range(frames)])
        self.assertEqual(slots, [(0, time) for time in times or ()])
        self.assertEqual(len(pictures), frames)
        self.assertGreater(len({p[4] for p in pictures}), 1)
        self.assertTrue(all(p[34] == p[3] == STORES + p[4] * fw.store_bytes(rows) for p in pictures))
        self.assertEqual(*fw.input()[:2])
        return pictures

    def test_mpeg2_reorders_and_ends(self):
        stream = encode("mpeg2video", 12, "-bf", "2", "-g", "6", "-q:v", "2", "-sc_threshold", "1000000000")
        pictures = self.play(2, stream, 12, MPEG2_ROWS)
        self.assertEqual({p[0] for p in pictures}, {I, P, B})
        table = self.fw.get(0x1350, 16)
        self.assertEqual(table[:5], (2, 3, 1, HEIGHT, WIDTH))
        self.assertEqual(table[7:9], (3, 1))
        self.assertEqual(table[10:12], (HEIGHT, WIDTH))

    def test_mpeg2_late_end(self):
        """A live CONFIG_END releases the last MPEG-2 picture and completes the next request."""
        fw = self.fw
        fw.feed(encode("mpeg2video", 3, "-bf", "0", "-g", "3"))
        fw.open(2, rows=MPEG2_ROWS)
        for _ in range(2):
            self.assertLess(fw.picture()[4], 6)
        fw.command(DECODE, ANY)
        fw.expect(LOW)
        fw.put(0x50, 2 | END)
        self.assertLess(fw.decoded()[4], 6)
        fw.command(DECODE, ANY)
        while (message := fw.wait(fw.message))[0] == SHOW:
            fw.shown.append(message[1])
        self.assertEqual(message, (DECODED, []))
        self.assertEqual(fw.get(0x1420), 0x666)
        self.assertEqual([fw.sample(frame, 5, 7)[0] for frame in fw.shown], list(map(level, range(3))))
        self.assertEqual(*fw.input()[:2])

    def test_h264_rate_follows_each_sequence_at_the_same_size(self):
        fw = self.fw
        stream = b"".join(encode("libx264", 2, "-bf", "0", rate=rate, first=2 * i)
                          for i, rate in enumerate((24, 60, 30, 60, 24)))
        fw.feed(stream)
        fw.open(1, end=True)
        codes = []
        for _ in range(5):
            fw.picture()
            codes.append(fw.get(0x1350 + 7 * 4))
            fw.picture()
            for frame in fw.shown:
                fw.command(RELEASE, *frame[:3])
            fw.shown.clear()
        self.assertEqual(codes, [2, 8, 5, 8, 2])

    def test_h264_reorders_and_ends(self):
        if b"libx264" not in subprocess.check_output(["ffmpeg", "-loglevel", "error", "-encoders"]):
            self.skipTest("FFmpeg has no libx264")
        self.play(1, encode("libx264", 12, "-bf", "2", "-g", "6", "-qp", "8"), 12)
        table = self.fw.get(0x1350, 16)
        self.assertEqual(table[3:5], (HEIGHT, WIDTH))
        self.assertEqual(table[7], 3)
        self.assertEqual(table[9] >> 8, 100)

    def test_other_sample_formats_are_reported(self):
        """The firmware hears that the frame is ready, but its store keeps the old pixels."""
        fw = self.fw
        fw.feed(encode("libx264", 3, "-pix_fmt", "yuv422p", "-bf", "0", "-qp", "8"))
        fw.open(1, end=True)
        while fw.picture()[4] != 0x666:
            pass
        refused, = sx7a_ledger.read(fw.video_fd).refused
        self.assertEqual((refused.place, refused.reads, len(fw.shown)), (2, 3, 3))

    def test_h264_in_band_end(self):
        """NAL 11 brings out the last pictures. Without CONFIG_END at the start the firmware hears nothing of it."""
        fw = self.fw
        data = encode("libx264", 6, "-bf", "2", "-g", "10", "-x264-params", "b-adapt=0", "-qp", "8")
        for pes in (False, True):
            with self.subTest(pes=pes):
                def feed(part):
                    fw.feed(packet(None, part, sized=True) if pes else part)

                feed(data)
                fw.open(1 | (PES if pes else 0))
                for _ in range(5):
                    self.assertLess(fw.picture()[4], 6)
                fw.command(DECODE, ANY)
                fw.expect(LOW)
                read = fw.input()[1]
                for part in (b"\0\0\0\1\x0a\x80", b"\0\0\0\1\x0b"):  # the second is cut off behind its first byte
                    feed(part)
                    fw.quiet()
                    self.assertEqual(fw.input()[1], read)
                feed(b"\x80\0\0\0")
                fw.expect(PICTURE)
                fw.expect(DECODED)
                self.assertLess(fw.get(0x1420), 6)
                while len(fw.shown) < 6:
                    fw.expect(SHOW)
                self.assertEqual([fw.sample(frame, 5, 7)[0] for frame in fw.shown], list(map(level, range(6))))
                fw.put(0x50, 1 | (PES if pes else 0) | END)  # the firmware sets it now, which is too late
                fw.command(DECODE, ANY)
                fw.expect(LOW)
                fw.quiet()
                self.assertEqual(len(fw.shown), 6)
                self.assertEqual(*fw.input()[:2])
                for frame in fw.shown:
                    fw.command(RELEASE, *frame[:3])
                fw.shown.clear()
                feed(data)  # the request is still open, so the stream goes on without another one
                self.assertLess(fw.decoded()[4], 6)
                fw.command(STOP)
                fw.expect(STOPPED)

    def test_the_end_of_one_movie_is_not_the_end_of_the_next(self):
        """The firmware sets END when a movie is over, and a flush leaves it there.

        The decoder reads the word only when it starts. In the next movie an
        empty ring means that the player is slow, and nothing else.
        """
        fw = self.fw
        pairs, _ = self.packets(12, "-bf", "0", "-g", "6")
        units = [unit for _, unit in pairs]
        fw.feed(b"".join(units[:6]))
        fw.open(1)
        fw.feed(LAST_UNIT)
        fw.put(0x50, 1 | END)
        self.assertEqual(self.finish(told=False), [level(n) for n in range(6)])
        fw.seek(b"".join(units[6:9]))
        for _ in range(2):
            self.assertLess(fw.picture()[4], 6)
        fw.command(DECODE, ANY)
        fw.expect(LOW)
        fw.quiet(SHOW)
        fw.feed(b"".join(units[9:]) + LAST_UNIT)
        fw.expect(PICTURE)
        fw.expect(DECODED)
        shown = self.levels(fw.shown)
        for frame in fw.shown:
            fw.command(RELEASE, *frame[:3])
        fw.shown.clear()
        self.assertEqual(shown + self.finish(told=False), [level(n) for n in range(6, 12)])

    def test_a_slow_player_fills_up_words(self):
        """Zeros fill the last word of a picture, and the next one begins with the short start code.

        A model that closes its parser at each empty ring counts such a zero twice. Its read pointer then runs past the
        write pointer, one more byte with every picture, and the firmware takes the ring for full.
        """
        fw = self.fw
        pairs, _ = self.packets(12, "-bf", "0", "-g", "6")
        units = [unit[bool(n):] for n, (_, unit) in enumerate(pairs)]
        units = [unit + bytes(-len(unit) % 4) for unit in units]
        self.assertTrue(any(unit.endswith(b"\0") for unit in units))
        fw.feed(units[0] + units[1])
        fw.open(1)
        fw.put(0x50, 1 | END)  # left over from the movie before
        shown = []
        for unit in (*units[2:], LAST_UNIT):
            self.assertLess(fw.picture()[4], 6)
            self.assertLess(fw.input()[1], fw.input()[0])  # the last picture waits for the start of the next
            shown += self.levels(fw.shown)
            for frame in fw.shown:
                fw.command(RELEASE, *frame[:3])
            fw.shown.clear()
            fw.feed(unit)
        self.assertEqual(shown + self.finish(told=False), [level(n) for n in range(12)])

    def packets(self, frames, *options):
        """Encode H.264 and return the packets, one picture each, in coding order."""
        pairs = demultiplex(encode("libx264", frames, *options, "-qp", "8", form="mpegts"))
        self.assertEqual(len(pairs), frames)
        times = sorted(time for time, _ in pairs)
        self.assertEqual(times, [times[0] + 3600 * n for n in range(frames)])
        return pairs, times

    def test_packets_date_their_pictures(self):
        """The time stamps leave in display order. The read pointer counts headers too."""
        pairs, times = self.packets(12, "-bf", "2", "-g", "6")
        self.assertNotEqual([time for time, _ in pairs], times)
        fw = self.fw
        for sized in (False, True):
            for pointer in (INPUT, INPUT + INPUT_SIZE - 700, INPUT + INPUT_SIZE - 5):
                with self.subTest(sized=sized, start=pointer - INPUT):
                    fw.input(pointer, pointer)
                    self.play(1 | PES, b"".join(packet(*pair, sized) for pair in pairs), 12, times=times)
                    fw.command(STOP)
                    fw.expect(STOPPED)
        # Bit 32 has a word of its own, and a time stamp can be missing.
        high = 1 << 32
        stream = b"".join(packet(None if n == 1 else time | high, data, stuffing=n)
                          for n, (time, data) in enumerate(pairs))
        self.play(1 | PES, stream, 12, times=[0 if time == pairs[1][0] else time | high for time in times])

    def test_packets_need_not_match_pictures(self):
        """A time stamp belongs to the first picture that starts in its packet."""
        pairs, times = self.packets(12, "-bf", "0", "-g", "6")
        stream = b"".join(data for _, data in pairs)
        starts, at = {}, 0
        for time, data in pairs:
            starts[at] = time
            at += len(data)
        for size in (40, 97, 311, 5000):
            pieces, dated = [], set()
            for at in range(0, len(stream), size):
                first = min((start for start in starts if at <= start < at + size), default=None)
                time = starts.get(first)
                dated.add(time)
                pieces.append(packet(time, stream[at:at + size], sized=True))
            with self.subTest(size=size):
                self.play(1 | PES, b"".join(pieces), 12, times=[time if time in dated else 0 for time in times])
                self.fw.command(STOP)
                self.fw.expect(STOPPED)

    def test_packets_survive_damage(self):
        """Noise between packets, a packet cut short and a cut header at the end."""
        pairs, times = self.packets(8, "-bf", "0", "-g", "1")
        packets = [packet(*pair, sized=True) for pair in pairs]
        noise = b"\0\0\1\xbe\0\4\xff\xff\xff\xff" + b"\0\0\0"
        cut = packet(times[3], pairs[3][1] + bytes(500), sized=True)[:-500]
        stream = noise + noise.join(packets[:3]) + cut + noise.join(packets[4:])
        self.play(1 | PES, stream + b"\0\0\1\xe0\0\0\x80", 8, times=times)

    def test_packets_that_arrive_in_pieces(self):
        """The ring can run dry anywhere, also inside a header or a start code."""
        fw = self.fw
        pairs, times = self.packets(8, "-bf", "0", "-g", "1")
        stream = b"".join(packet(*pair) for pair in pairs)
        second = len(packet(*pairs[0]))
        fw.put(0x50, 1 | PES)
        fw.command(START)
        fw.expect(STARTED)
        fw.command(PARSE)
        for n in range(second + 40):
            fw.feed(stream[n:n + 1])
            time.sleep(.0002)
        fw.expect(SEQUENCE)
        fw.expect(PICTURE)
        fw.attach(6)
        fw.picture()
        # The second picture has started, so the pointer rests at its header.
        self.assertEqual(fw.input()[1], INPUT + second)
        fw.feed(stream[second + 40:])
        while len(fw.shown) < 3:
            fw.picture()
        self.assertEqual([fw.slot(frame) for frame in fw.shown[:3]], [(0, time) for time in times[:3]])

    def levels(self, frames):
        return [self.fw.sample(frame, 5, 7)[0] for frame in frames]

    def finish(self, told=True):
        """Decode to the end of the stream and return the levels in the order shown."""
        fw, levels, more = self.fw, [], True
        while more:
            more = fw.goes_on(told)
            levels += self.levels(fw.shown)
            for frame in fw.shown:
                fw.command(RELEASE, *frame[:3])
            fw.shown.clear()
        return levels

    def vp8(self, frames, *hidden, size=(WIDTH, HEIGHT), first=0):
        """Encode VP8 and return each picture with its head. The hidden ones keep everything but the bit for that."""
        pictures = pieces(encode("libvpx", frames, "-qmin", "0", "-qmax", "2", "-b:v", "20M", "-g", "6",
                                 "-auto-alt-ref", "0", form="ivf", size=size, first=first))
        self.assertEqual(len(pictures), frames)
        return [head(0x32, bytes(8) + (bytes([picture[0] & ~16]) + picture[1:] if n in hidden else picture), size)
                for n, picture in enumerate(pictures)]

    def turns(self, count):
        """Return the levels of the pictures that have come out, None for a hidden one, and give them back."""
        fw = self.fw
        while len(fw.shown) < count:
            fw.expect(SHOW)
        fw.quiet()
        frames = fw.shown[:]
        fw.shown.clear()
        self.assertEqual(len(frames), count)
        for frame in frames:
            if frame[0] == 0x100:
                self.assertEqual(frame[1:], [0] * 6)
            else:
                fw.command(RELEASE, *frame[:3])
        return [None if frame[0] == 0x100 else self.levels([frame])[0] for frame in frames]

    def test_vp8_comes_out_one_picture_late(self):
        """The firmware hears of a hidden picture when its turn comes. The begin of a stream brings the last one out."""
        fw = self.fw
        units = self.vp8(12, 2, 3, 9)
        # Neither an end nor a picture before the first begin counts, nor zeros between two pictures.
        fw.feed(b"\0\0\1\x34" + units[1] + begin() + b"\0\0\0".join(units) + b"\0\0")
        fw.open(10)
        self.assertEqual(fw.get(0x1350, 12), (3, 0, 1, HEIGHT, WIDTH, 0, 0, 5, 0, 0, HEIGHT, WIDTH))
        due = [None if n in (2, 3, 9) else level(n) for n in range(12)]
        for n in range(12):
            info = fw.picture()
            self.assertEqual((info[0], info[7:9]), (P if n % 6 else I, (HEIGHT, WIDTH)))
            self.assertLess(info[4], 6)
            self.assertEqual(self.turns(min(n, 1)), due[max(n - 1, 0):n])
        # The end of the input is no end of the stream.
        fw.put(0x50, 10 | END)
        fw.command(DECODE, ANY)
        fw.expect(LOW)
        fw.quiet()
        fw.feed(begin())
        self.assertEqual(self.turns(1), due[-1:])
        self.assertEqual(fw.input()[0] - fw.input()[1], 2 + len(begin()))
        # It goes on with a key picture, and nothing is said about the same size.
        units = self.vp8(2, first=20)
        fw.feed(units[1] + units[0] + units[1])
        fw.expect(PICTURE)
        fw.expect(DECODED)
        self.assertEqual(self.turns(0), [])
        fw.picture()
        self.assertEqual(self.turns(1), [level(20)])

    def test_vp8_takes_its_size_from_the_begin(self):
        fw = self.fw
        large, small = self.vp8(3), self.vp8(3, size=SMALL, first=3)
        fw.feed(begin() + b"".join(large) + begin(SMALL) + b"".join(small))
        fw.open(10, stores=8)
        for n in range(3):
            fw.picture()
        self.assertEqual(self.turns(2), [level(0), level(1)])
        fw.command(DECODE, ANY)
        for event in (SEQUENCE, RESIZED, PICTURE):
            fw.expect(event)
        self.assertEqual(self.turns(1), [level(2)])
        self.assertEqual(fw.get(0x1350, 5)[3:], SMALL[::-1])
        fw.attach(8, SMALL[1])
        fw.expect(DECODED)
        fw.picture()
        self.assertEqual(self.turns(1), [level(3)])
        # A begin of an impossible size is none. So the key picture behind it has another size and never comes out.
        fw.feed(begin((2064, 1080)) + large[0] + small[1])
        for due in ([level(4)], [level(5)], []):
            fw.picture()
            self.assertEqual(self.turns(len(due)), due)

    def test_vp8_arrives_in_pieces_and_goes_on_after_a_flush(self):
        fw = self.fw
        units = self.vp8(6)
        stream = begin() + b"".join(units)
        fw.put(0x50, 10)
        fw.command(START)
        fw.expect(STARTED)
        fw.command(PARSE)
        for n in range(len(begin()) + len(units[0]) - 1):
            fw.feed(stream[n:n + 1])
        fw.expect(LOW)
        fw.quiet()
        fw.feed(stream[len(begin()) + len(units[0]) - 1:])
        fw.expect(SEQUENCE)
        fw.expect(PICTURE)
        fw.attach(6)
        for n in range(3):
            fw.picture()
            self.assertEqual(self.turns(min(n, 1)), [level(n - 1)] * (n > 0))
        # The last picture is gone. The begin still counts, and a key picture has to come first.
        fw.seek(units[4] + b"".join(units[:2]))
        fw.picture(INTRA)
        self.assertEqual(self.turns(0), [])
        fw.picture(REFERENCE)
        self.assertEqual(self.turns(1), [level(0)])

    def test_new_size_waits_for_memory(self):
        """Old frames come out first. Then the decoder needs stores of the new size."""
        fw = self.fw
        for format, codec, align, (columns, rows) in (
                (1, "libx264", 16, SMALL), (2, "mpeg2video", 32, SMALL),
                (1, "libx264", 16, (WIDTH, SMALL[1])), (1, "libx264", 16, (SMALL[0], HEIGHT))):
            options = "-bf", "2", "-g", "6", *(("-qp", "8") if format == 1 else ("-q:v", "2"))
            stream = encode(codec, 8, *options) + encode(codec, 12, *options, size=(columns, rows), first=8)
            tall, low = HEIGHT + align - 1 & -align, rows + align - 1 & -align
            big, small = fw.store_bytes(tall), fw.store_bytes(low)
            with self.subTest(codec=codec, columns=columns, rows=rows):
                fw.feed(stream)
                fw.open(format, stores=12, end=True, rows=tall)
                for _ in range(8):
                    self.assertEqual(fw.picture()[7:9], (HEIGHT, WIDTH))
                fw.command(DECODE, ANY)
                fw.expect(SEQUENCE)
                old = fw.shown[:]
                fw.shown.clear()
                self.assertEqual(self.levels(old), [level(n) for n in range(8)])
                fw.expect(RESIZED)
                fw.expect(PICTURE)
                self.assertEqual(fw.get(0x1350, 16)[3:5], (rows, columns))
                fw.quiet()
                # The firmware still shows three of them. Their numbers have a new meaning now.
                for frame in old[:5]:
                    fw.command(RELEASE, *frame[:3])
                kept = [(frame[1], frame[1] + big) for frame in old[5:]]
                size = 12 * big
                fw.put(0xC8, STORES, size)
                fw.command(ATTACH)
                self.assertEqual(fw.expect(MEMORY), [size // small * 0x10001])
                stores = [(STORES + n * small, STORES + (n + 1) * small) for n in range(size // small)]
                usable = [all(end <= a or b <= start for a, b in kept) for start, end in stores]
                self.assertIn(False, usable)
                # The request of before goes on without a new command.
                fw.expect(DECODED)
                pictures = [fw.get(0x1410, 38)]
                while len(pictures) < sum(usable):
                    pictures.append(fw.picture())
                self.assertEqual({p[4] for p in pictures}, {n for n, free in enumerate(usable) if free})
                self.assertTrue(all(p[3] == STORES + p[4] * small and p[7:9] == (rows, columns) for p in pictures))
                fw.command(DECODE, ANY)
                fw.quiet(SHOW)
                self.assertEqual(self.levels(old[5:]), [level(n) for n in range(5, 8)])
                for command, event in ((RESET, CLEARED), (STOP, STOPPED)):
                    fw.command(command)
                    fw.expect(event)

    def test_release_names_the_frame_by_its_address(self):
        """After a new size, an old and a new frame can have the same number."""
        fw = self.fw
        options = "-bf", "0", "-g", "6", "-qp", "8"
        fw.feed(encode("libx264", 2, *options) + encode("libx264", 12, *options, size=SMALL, first=2))
        fw.open(1, stores=6, end=True)
        fw.picture()
        fw.picture()
        fw.command(DECODE, ANY)
        for event in (SEQUENCE, RESIZED, PICTURE):
            fw.expect(event)
        old = fw.shown[:]
        self.assertEqual([frame[0] for frame in old], [0, 1])
        fw.shown.clear()
        # Memory elsewhere, so that no old frame is in the way.
        base, small = STORES + (1 << 20), fw.store_bytes(SMALL[1])
        fw.put(0xC8, base, 3 * small)
        fw.command(ATTACH)
        self.assertEqual(fw.expect(MEMORY), [0x30003])
        fw.expect(DECODED)
        fw.picture()
        fw.picture()
        new = fw.shown[:]
        self.assertEqual([frame[0] for frame in new[:2]], [0, 1])
        fw.command(DECODE, ANY)
        for frame in old:
            fw.command(RELEASE, *frame[:3])
        fw.command(RELEASE, 0, base + small, 0)
        fw.command(RELEASE, 7, base, 0)
        fw.quiet(SHOW)
        fw.command(RELEASE, *new[1][:3])
        fw.expect(PICTURE)
        fw.expect(DECODED)
        self.assertEqual(fw.get(0x1410, 38)[4], 1)

    def test_size_counts_in_macroblocks(self):
        """The firmware attaches no memory when only the cropping differs."""
        options = "-bf", "2", "-g", "6", "-qp", "8"
        self.fw.feed(encode("libx264", 6, *options)
                     + encode("libx264", 6, *options, size=(WIDTH - 14, HEIGHT - 14), first=6))
        self.fw.open(1, end=True)
        self.assertEqual(self.finish(), [level(n) for n in range(12)])
        self.assertFalse(self.fw.resized)

    def test_requests_name_the_pictures_they_accept(self):
        """After a flush in the middle of a group, decoding starts at the next I picture.

        The B pictures behind it still need the group before, so the
        second request passes over them too. The firmware goes back in the
        same way.
        """
        fw = self.fw
        pairs, _ = self.packets(18, "-bf", "2", "-g", "6", "-x264-params", "open-gop=1:b-adapt=0")
        units = [unit for _, unit in pairs]
        fw.feed(b"".join(units[:3]))
        fw.open(1, end=False)
        fw.picture(INTRA)
        entry = next(n for n, unit in enumerate(units) if n > 2 and unit != without_parameters(unit))
        self.assertGreater(entry, 3)
        for _ in range(8):  # more than there are stores
            fw.seek(b"".join(units[2:]))
            self.assertEqual(fw.picture(INTRA)[0], I)
            self.assertEqual(fw.input()[0] - fw.input()[1], sum(map(len, units[entry + 1:])))
            self.assertEqual(fw.picture(REFERENCE)[0], P)
        for _ in range(3):
            fw.picture()
        for frame in fw.shown:
            fw.command(RELEASE, *frame[:3])
        fw.seek(b"".join(units[2:]) + LAST_UNIT)
        fw.picture(INTRA)
        fw.picture(REFERENCE)
        seen = self.finish(told=False)
        self.assertEqual(seen, sorted(seen))
        self.assertEqual(seen[-1], level(17))
        # An I picture, two B pictures left out in front of it, and all the others.
        self.assertEqual(len(seen), 18 - (seen[0] - 40) // 6)

    def test_recovery_points_are_entries(self):
        """A stream with gradual refresh has no I picture after its first."""
        fw = self.fw
        pairs, _ = self.packets(18, "-bf", "0", "-g", "6", "-intra-refresh", "1")
        units = [unit for _, unit in pairs]
        entry = next(n for n, unit in enumerate(units) if n > 2 and unit != without_parameters(unit))
        rest = [units[2], *map(without_parameters, units[3:])]
        fw.feed(b"".join(units[:3]))
        fw.open(1)
        fw.picture(INTRA)
        fw.seek(b"".join(rest))
        self.assertEqual(fw.picture(INTRA)[0], P)
        self.assertEqual(fw.input()[0] - fw.input()[1], sum(map(len, rest[entry - 1:])))

    def test_parameter_sets_outlast_a_flush(self):
        """A stream can go on without them, wherever the input was cut."""
        fw = self.fw
        pairs, _ = self.packets(12, "-bf", "2", "-g", "6")
        units = [unit for _, unit in pairs]
        rest = b"".join(map(without_parameters, units[6:]))
        self.assertLess(len(rest), len(b"".join(units[6:])))
        for cut in (*range(5, 14), 40, len(units[1])):
            with self.subTest(cut=cut):
                fw.feed(units[0] + units[1][:cut])
                fw.open(1, end=False)
                fw.picture(INTRA)
                fw.command(DECODE, ANY)
                fw.expect(LOW)
                fw.seek(rest + LAST_UNIT)
                self.assertEqual(fw.picture(INTRA)[0], I)
                self.assertEqual(self.finish(told=False), [level(n) for n in range(6, 12)])
                fw.command(STOP)
                fw.expect(STOPPED)

    def test_pictures_that_cannot_be_decoded_give_their_stores_back(self):
        """Forty pictures name parameters that do not exist. There are six stores."""
        fw = self.fw
        pairs, _ = self.packets(12, "-bf", "2", "-g", "6")
        units = [unit for _, unit in pairs]
        broken = b"\0\0\0\1\x09\xf0\0\0\0\1\x41\xcd\x12\x34\x56\x78\x9a" * 40
        fw.feed(b"".join(units[:6]) + broken + b"".join(units[6:]))
        fw.open(1, end=True)
        self.assertEqual(self.finish(), [level(n) for n in range(12)])

    def test_shows_the_scanned_frame(self):
        fw = self.fw
        fw.feed(encode("libx264", 6, "-bf", "0", "-g", "6", "-qp", "4"))
        fw.open(1, end=True)
        while len(fw.shown) < 3:
            fw.picture()
        for n, (store, at, chroma, *_) in enumerate(fw.shown[:3]):
            # Upper memory: the plain RAM offset or the AV address, and
            # any line of the frame, name the same store.
            for luma in (at, at - 0x30000000, at + PITCH):
                sequence, width, height, pixels = fw.scan(luma)
                self.assertEqual((width, height, len(pixels)), (WIDTH, HEIGHT, WIDTH * HEIGHT * 4))
                y = 1192 * (level(n) - 16) + 512
                expected = [min(255, max(0, v >> 10)) for v in
                            (y + 2066 * -28, y - 401 * -28 - 832 * 22, y + 1634 * 22)]
                self.assertEqual([*pixels[:3]], expected)
                self.assertEqual(pixels[:4] * (WIDTH * HEIGHT), pixels)
                self.assertIsNone(fw.screen.read(sequence))
        for luma, blank in ((fw.shown[0][1], 1), (0, 0), (0x02000000, 0), (0xFFFFFFF0, 0)):
            self.assertEqual(fw.scan(fw.shown[0][1])[1], WIDTH)
            self.assertEqual(fw.scan(luma, blank)[1:], (0, 0, b""))

    def test_waits_for_input_and_for_stores(self):
        fw = self.fw
        stream = encode("mpeg2video", 8, "-bf", "0", "-g", "4", "-q:v", "2")
        fw.put(0x50, 2)
        fw.command(START)
        fw.expect(STARTED)
        fw.command(PARSE)
        fw.expect(LOW)
        time.sleep(.02)
        self.assertIsNone(fw.message())
        fw.feed(stream)
        fw.expect(SEQUENCE)
        fw.expect(PICTURE)
        fw.attach(2, MPEG2_ROWS)
        fw.picture()
        fw.picture()
        fw.command(DECODE, 1)
        time.sleep(.05)
        while (message := fw.message()):
            self.assertNotEqual(message[0], DECODED)
            if message[0] == SHOW:
                fw.shown.append(message[1])
        self.assertTrue(fw.shown)
        fw.command(RELEASE, *fw.shown[0][:3])
        while fw.wait(fw.message)[0] != DECODED:
            pass

    def test_control_commands_answer_in_every_state(self):
        fw = self.fw
        for command, event in ((ABORT, ABORTED), (RESET, CLEARED), (STOP, STOPPED)):
            fw.command(command)
            fw.expect(event)
        fw.feed(encode("mpeg2video", 3, "-g", "1"))
        fw.open(2, rows=MPEG2_ROWS)
        fw.picture()
        fw.command(RESET)
        fw.expect(CLEARED)
        self.assertEqual(*fw.input()[:2])
        # The next stream has nothing from this one, neither size nor memory.
        for early in (False, True):
            fw.command(STOP)
            fw.expect(STOPPED)
            fw.put(0x50, 2)
            fw.command(START)
            fw.expect(STARTED)
            if early:
                fw.command(ATTACH)
                self.assertEqual(fw.expect(MEMORY), [0])
            # The firmware hears of the sequence without asking for it.
            fw.feed(encode("mpeg2video", 3, "-g", "1"))
            fw.command(DECODE, INTRA)
            for event in (SEQUENCE, RESIZED, PICTURE):
                fw.expect(event)
            fw.quiet()
            fw.attach(6, MPEG2_ROWS)
            fw.expect(DECODED)
        # Formats without a decoder still start and stop.
        fw.put(0x50, 7)
        for command, event in ((START, STARTED), (PARSE, LOW), (STOP, STOPPED)):
            fw.command(command)
            fw.expect(event)

    def test_masked_event_is_queued_without_interrupt(self):
        fw = self.fw
        before = fw.word(EVENTS)
        fw.put(0x38, 0)
        fw.command(ABORT)
        fw.expect(ABORTED)
        self.assertEqual(fw.word(EVENTS), before)
        fw.put(0x38, 1 << ABORTED)
        fw.command(ABORT)
        fw.expect(ABORTED)
        self.assertEqual(fw.word(EVENTS), before + 1)

    def test_bad_guest_pointers_are_refused(self):
        fw = self.fw
        fw.feed(encode("mpeg2video", 3, "-g", "1"))
        fw.put(0x50, 2)
        for command, event in ((START, STARTED), (PARSE, SEQUENCE)):
            fw.command(command)
            fw.expect(event)
        fw.expect(PICTURE)
        for pitch, *region in ((PITCH, 0xFFFFF000, 0xFFFFFFFF), (PITCH, 0x3FF00000, 0x01000000),
                               (PITCH, STORES, 1000), (PITCH, 0, 0), (WIDTH - 16, STORES, 1 << 20)):
            fw.put(0x44, pitch)
            fw.put(0xC8, *region)
            fw.command(ATTACH)
            self.assertEqual(fw.expect(MEMORY), [0])
        fw.command(DECODE, 1)
        time.sleep(.02)
        self.assertIsNone(fw.message())
        for words in ((0xFFFFFFFC, 0, 0xFFFFFFF0, 4), (INPUT, INPUT, 0x3FFFFFFF, 0), (1, 2, 3, 0x7FFFFFFF)):
            fw.input(*words)
            fw.command(RESET)
            fw.expect(CLEARED)
            fw.command(PARSE)
        for at in (0xFFFFFFFD, 0, 0xFFFC, 0x17FF4, BLOCK):
            fw.put(0x6C, at)
            fw.command(PARSE)
        time.sleep(.02)
        self.assertIsNone(fw.proc.poll())
        # A frame without a usable slot is shown without one.
        pairs, _ = self.packets(3, "-bf", "0", "-g", "1")
        for slots in ((SLOTS, SLOT, SLOT), (0xFFFFFF00, 0, SLOT), (SLOTS + 2, 0, SLOT), (SLOTS, 0, 0x5C)):
            fw.boot()
            fw.put(0x14C, *slots)
            fw.feed(b"".join(packet(*pair) for pair in pairs))
            fw.open(1 | PES, end=True)
            fw.shown.clear()
            while fw.picture()[4] != 0x666:
                pass
            expected = [SLOTS, 0, 0] if slots[1] else [0, 0, 0]
            self.assertEqual([frame[5] for frame in fw.shown], expected)
        fw.put(0x08, 0x10, 0x20, 0xFFFFFFF0, 0xFFFFFFFF)
        fw.bump(COMMANDS)
        fw.put(0x20, 7, 9, 0, 0xFFFFFFFC)
        time.sleep(.02)
        self.assertIsNone(fw.proc.poll())
        fw.boot()


if __name__ == "__main__":
    unittest.main()
