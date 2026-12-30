# SPDX-License-Identifier: GPL-2.0-or-later
"""Step the real decoder process in AV virtual ns, with no running CPU.

The artificial AV core publishes a time, then rings the same doorbell as
hardware/lumo-avd.h. Host sleeps in Firmware.wait only bound the tests.
Neither host load nor libavcodec speed decides when a picture is due.
"""

from contextlib import ExitStack
import os
import shutil
import struct
import subprocess
import unittest
from unittest.mock import patch

from sim import board_counters, board_monitor, decoder, media
from tests.test_decoder import (ABORT, ABORTED, ANY, ATTACH, B, CLEARED, COMMANDS, DECODE, DECODED, END,
                                EVENTS, HEIGHT, I, INPUT, INPUT_SIZE, INTRA, LOW, MEMORY, MPEG2_ROWS, P, PAGE, PARSE,
                                PES, PICTURE, RELEASE, RESET, SEQUENCE, SHOW, SLOTS, START, STARTED, STOP, STOPPED,
                                STORES, STORES_FILE, WIDTH, Firmware, encode, level, packet)

CLOCK, ALARM = 22, 24
SKIP = 10
FRAME = WIDTH * HEIGHT * 3 // 2


class Clocked(Firmware):
    def tick(self, ns):
        with memoryview(self.video) as raw, raw.cast("Q") as words:
            words[(PAGE + 4 * CLOCK) // 8] = ns + 1
        self.bump(COMMANDS)

    def alarm(self):
        return struct.unpack_from("<Q", self.video, PAGE + 4 * ALARM)[0]

    def stats(self):
        return self.wait(lambda: board_counters.decoder_activity(self.video_fd))

    def submit(self, stream=0):
        self.command(DECODE, ANY, stream=stream)
        return self.wait(self.alarm)


@unittest.skipUnless(shutil.which("ffmpeg") and decoder.build(), "Needs FFmpeg and its headers")
class DecoderTiming(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if b"libx264" not in subprocess.check_output(["ffmpeg", "-loglevel", "error", "-encoders"]):
            raise unittest.SkipTest("Needs libx264")
        cls.intra = encode("libx264", 1, "-g", "1", "-qp", "8")

    def setUp(self):
        self.fw = Clocked(self.enterContext(ExitStack()))
        self.start = (1 << 32) - 100
        self.fw.tick(self.start)
        self.fw.boot()

    def test_graphics_transfers_reduce_the_optional_shared_budget(self):
        with patch.dict(os.environ, LUMO_AVD_SHARED_MB_S="1200", LUMO_AVD_BUS_MB_S="1200"), \
                patch.object(decoder, "build", decoder.build.__wrapped__):
            fw = Clocked(self.enterContext(ExitStack()))
        now = self.start
        fw.tick(now)
        fw.boot()
        self.assertEqual(fw.stats().shared_mb_s, 1200)
        times = []
        for n in range(3):
            if n == 1:
                # One 40 ms interval containing 8 MB of GPU writes and
                # 16 MB of 2D transfers. The last interval is idle.
                with memoryview(fw.video) as view, view.cast("Q") as words:
                    words[0x6350 // 8] = 8000000
                    words[0x6358 // 8] = 16000000
            now += 40000000
            fw.tick(now)
            fw.feed(self.intra)
            fw.open(1, end=True)
            due = fw.submit()
            times.append(due - now)
            self.assertEqual(fw.stats().graphics_bytes_s, 600000000 if n == 1 else 0)
            fw.tick(due)
            fw.expect(DECODED)
            fw.expect(SHOW)
        self.assertEqual(times[0], times[2])
        self.assertGreater(times[1], times[0])
        self.assertEqual(fw.stats().graphics_ns, times[1] - times[0])

    def test_completion_owns_pointer_pixels_slot_and_interrupt(self):
        fw = self.fw
        payload = packet(90000, self.intra, sized=True, stuffing=11)
        start = INPUT + INPUT_SIZE - 5
        fw.input(start, start)
        fw.feed(payload)
        fw.open(1 | PES, end=True)
        fw.put(0x1410, 0xBAD)
        irq = 4  # BOOTED, STARTED, PICTURE and MEMORY. SEQUENCE is masked.
        fw.wait(lambda: fw.word(EVENTS) == irq)
        due = fw.submit()
        self.assertGreater(due, self.start)
        fw.tick(due - 1)
        fw.quiet()
        self.assertTrue(fw.stats().av_clock)
        self.assertEqual((fw.stats().pending, fw.stats().completed), (1, 0))
        self.assertEqual(fw.word(EVENTS), irq)
        self.assertEqual(fw.get(0x1410), 0xBAD)
        self.assertEqual(fw.input()[1], start)
        self.assertEqual(fw.ram[STORES_FILE], 0)
        self.assertEqual(fw.ram[SLOTS + 16:SLOTS + 24], bytes(8))
        fw.tick(due)
        fw.expect(DECODED)
        frame = fw.expect(SHOW)
        self.assertEqual(fw.slot(frame), (0, 90000))
        self.assertEqual(fw.sample(frame, 0, 0), (level(0), 100, 150))
        self.assertEqual(*fw.input()[:2])
        fw.wait(lambda: fw.word(EVENTS) == irq + 2)
        self.assertEqual(fw.alarm(), 0)
        stats = fw.stats()
        self.assertEqual((stats.completed, stats.pending, stats.late_ns), (1, 0, 0))
        self.assertEqual((stats.requests, stats.ends, stats.remaining_bytes), (1, 0, 0))
        self.assertEqual(stats.ready, 1)
        self.assertEqual((stats.input_bytes, stats.reference_bytes, stats.output_bytes), (len(payload), 0, FRAME))
        self.assertEqual(stats.last_ns, due - self.start)
        self.assertEqual(stats.core_ns + stats.bus_ns, stats.last_ns)
        blocks = WIDTH * HEIGHT // 256
        self.assertEqual(stats.core_ns, 50000 + (blocks * 10**9 + stats.blocks_s - 1) // stats.blocks_s
                         + 8 * len(self.intra))
        self.assertEqual(stats.bus_ns, ((len(payload) + FRAME) * 1000 + stats.bus_mb_s - 1) // stats.bus_mb_s)
        self.assertEqual((stats.rated, stats.over_period, stats.rejected), (1, 0, 0))
        self.assertEqual(fw.picture()[4], 0x666)
        self.assertEqual(fw.stats(), stats._replace(requests=2, ends=1))  # no work for an end marker
        lines = board_monitor.describe("media", dict(media={}, decoder=stats), ())
        self.assertIn("AV virtual clock", lines)
        self.assertIn(f"Frame writes  {FRAME:,} B", lines)
        self.assertIn("Over one source frame period  0 of 1", lines)

    def test_scan_change_and_decode_on_one_doorbell(self):
        # Publish the scan before posting the command, without waking the
        # decoder separately. The first job sees an idle display, then the
        # same picture is scanned at 50 Hz and finally blanked.
        fw = self.fw
        now = self.start
        times = []
        for blank in (None, 0, 1):
            fw.feed(self.intra)
            fw.open(1, end=True)
            if blank is not None:
                fw.publish_scan(STORES, blank=blank, period=20000000)
            due = fw.submit()
            times.append(due - now)
            fw.tick(due)
            fw.expect(DECODED)
            self.assertEqual(fw.expect(SHOW)[1], STORES)
            now = due
        self.assertGreater(times[1], times[0])
        self.assertEqual(times[2], times[0])
        self.assertEqual(fw.stats().scan_ns, times[1] - times[0])

    def test_shared_engine_and_scan_out(self):
        fw = self.fw
        fw.feed(self.intra)
        fw.open(1, end=True)
        # A second stream reads the same input but has its own descriptor
        # and a distinct region for its output.
        second = STORES + (1 << 20)
        fw.input(INPUT + len(self.intra), stream=1)
        fw.put(0x54, 1 | END)
        fw.put(0xC8 + 0x2C, second)
        for op, event in ((START, STARTED), (PARSE, SEQUENCE), (ATTACH, MEMORY)):
            fw.command(op, stream=1)
            fw.expect(event)
            if op == PARSE:
                fw.expect(PICTURE)
        first = fw.submit()
        fw.submit(stream=1)
        fw.wait(lambda: fw.stats().pending == 2)
        self.assertEqual(fw.alarm(), first)
        fw.tick(first)
        fw.expect(DECODED)
        frame = fw.expect(SHOW)
        self.assertEqual(frame[1], STORES)
        self.assertEqual(fw.input(stream=1)[1], INPUT)
        duration = first - self.start
        self.assertEqual(fw.alarm(), first + duration)
        # The scan engine remains responsive with the second job pending.
        fw.scan(frame[1], period=20000000)
        self.assertEqual(fw.stats().scan_bytes_s, FRAME * 50)
        fw.tick(first + duration)
        fw.expect(DECODED)
        self.assertEqual(fw.expect(SHOW)[1], second)
        self.assertEqual(fw.stats().wait_ns, duration)
        self.assertEqual(fw.stats().scan_ns, 0)  # the scan started after submission
        fw.feed(self.intra)
        fw.open(1, end=True)
        third = fw.submit()
        self.assertGreater(third, first + 2 * duration)
        fw.tick(third)
        fw.expect(DECODED)
        fw.expect(SHOW)
        self.assertEqual(fw.stats().scan_ns, third - first - 2 * duration)
        fw.scan(0, blank=1)
        self.assertEqual(fw.stats().scan_bytes_s, 0)

    def test_blank_on_reboot_releases_the_old_scan_budget(self):
        fw = self.fw
        fw.feed(self.intra)
        fw.open(1, end=True)
        due = fw.submit()
        fw.tick(due)
        fw.expect(DECODED)
        frame = fw.expect(SHOW)
        fw.scan(frame[1], period=20000000)
        self.assertEqual(fw.stats().scan_bytes_s, FRAME * 50)
        # A halt clears the picture even without another scan notification.
        # The new epoch's first picture must have the idle bus available.
        fw.boot()
        self.assertEqual(fw.screen.header()[1:3], (0, 0))
        self.assertEqual(fw.stats().scan_bytes_s, 0)
        fw.feed(self.intra)
        fw.open(1, end=True)
        second = fw.submit()
        self.assertEqual(second - due, due - self.start)
        fw.tick(second)
        fw.expect(DECODED)
        fw.expect(SHOW)
        self.assertEqual((fw.stats().completed, fw.stats().scan_ns), (2, 0))

    def test_flush_stop_skip_and_new_epoch_cancel_pending_work(self):
        fw = self.fw
        skips = 0
        for count, (op, event) in enumerate(((ABORT, ABORTED), (RESET, CLEARED), (STOP, STOPPED),
                                             (START, STARTED), (SKIP, DECODED), (None, None)), 1):
            with self.subTest(command=op):
                fw.input(INPUT, INPUT)
                fw.feed(self.intra)
                fw.open(1, stores=1, end=True)
                due = fw.submit()
                if op is None:
                    fw.boot()
                else:
                    fw.command(op)
                    fw.expect(event)
                if op == SKIP:
                    self.assertEqual(fw.get(0x1410 + 16), 0x100)
                    skips += 1
                self.assertEqual(fw.alarm(), 0)
                fw.tick(due + 1)
                fw.quiet()
                self.assertEqual(fw.ram[STORES_FILE], 0)
                stats = fw.stats()
                self.assertEqual((stats.cancelled, stats.completed, stats.pending), (count, 0, 0))
                self.assertEqual(stats.skipped, skips)
                self.assertEqual(stats.input_bytes + stats.reference_bytes + stats.output_bytes, 0)

    def test_filtering_does_not_decode_or_charge_a_picture_twice(self):
        fw = self.fw
        fw.feed(encode("libx264", 4, "-bf", "0", "-g", "10", "-qp", "8"))
        fw.open(1, end=True)
        fw.tick(fw.submit())
        fw.expect(DECODED)
        fw.expect(SHOW)
        before = fw.stats()
        self.assertEqual(fw.picture(INTRA)[4], 0x666)
        self.assertGreater(before.remaining_bytes, 0)
        self.assertEqual(fw.stats(), before._replace(requests=2, ends=1, filtered=3))
        self.assertEqual(*fw.input()[:2])

    def test_memory_reattach_with_a_picture_in_flight(self):
        fw = self.fw
        fw.feed(self.intra)
        fw.open(1, stores=1, end=True)
        first = fw.submit()
        fw.tick(first - 1)
        # Unlike the stock driver, replace the whole region without a
        # resolution event. No store from the old layout may be written.
        new = STORES + (1 << 20)
        fw.put(0xC8, new)
        fw.raw_command(ATTACH)
        self.assertEqual(fw.expect(MEMORY), [0x10001])
        second = fw.wait(fw.alarm)
        self.assertEqual(second, first - 1 + (first - self.start))
        fw.tick(first)
        fw.quiet()
        self.assertEqual(fw.input()[1], INPUT)
        self.assertEqual(fw.ram[STORES_FILE + (1 << 20)], 0)
        fw.tick(second + 3000000)  # wake the worker late
        fw.expect(DECODED)
        frame = fw.expect(SHOW)
        self.assertEqual(frame[1], new)
        self.assertEqual(fw.sample(frame, 0, 0), (level(0), 100, 150))
        self.assertEqual(fw.ram[STORES_FILE], 0)
        stats = fw.stats()
        self.assertEqual((stats.requests, stats.cancelled, stats.completed, stats.ready), (1, 1, 1, 1))
        self.assertEqual((stats.late_ns, stats.last_ns), (3000000, first - self.start))
        self.assertEqual((stats.input_bytes, stats.output_bytes), (len(self.intra), FRAME))

    def test_only_a_free_store_can_start_the_clock(self):
        fw = self.fw
        fw.feed(self.intra * 2)
        fw.open(1, stores=1, end=True)
        first = fw.submit()
        fw.tick(first)
        fw.expect(DECODED)
        frame = fw.expect(SHOW)
        fw.command(DECODE, ANY)
        now = first + 1000000000
        fw.tick(now)
        fw.quiet()
        self.assertEqual(fw.alarm(), 0)
        self.assertEqual(fw.stats().pending, 0)
        fw.command(RELEASE, *frame[:3])
        fw.expect(SEQUENCE)
        fw.expect(PICTURE)
        self.assertEqual(fw.wait(fw.alarm), now + first - self.start)
        fw.tick(fw.alarm())
        fw.expect(DECODED)
        fw.expect(SHOW)
        self.assertEqual(fw.stats().completed, 2)

    def test_starved_mvc_request_waits_for_input_before_starting(self):
        fw = self.fw
        fw.feed(self.intra * 2)
        fw.open(11)  # MVC selects the other H.264 configuration
        first = fw.submit()
        fw.tick(first)
        fw.expect(DECODED)
        fw.expect(SHOW)
        fw.command(DECODE, ANY)
        fw.expect(LOW)
        now = first + 5000000000
        fw.tick(now)
        fw.quiet()
        self.assertEqual((fw.alarm(), fw.stats().pending), (0, 0))
        fw.feed(self.intra)
        fw.expect(SEQUENCE)
        fw.expect(PICTURE)
        second = fw.wait(fw.alarm)
        self.assertEqual(second - now, first - self.start)
        fw.command(DECODE, ANY)
        fw.command(PARSE)
        fw.tick(second - 1)
        fw.quiet()
        fw.tick(second)
        fw.expect(DECODED)
        fw.expect(SHOW)
        self.assertEqual((fw.stats().requests, fw.stats().completed), (2, 2))

    def test_mpeg2_keeps_its_own_behavior_with_a_frozen_clock(self):
        fw = self.fw
        fw.feed(encode("mpeg2video", 1, "-g", "1"))
        fw.open(2, rows=MPEG2_ROWS, end=True)
        self.assertLess(fw.picture()[4], 6)
        self.assertEqual(fw.picture()[4], 0x666)
        self.assertEqual((fw.alarm(), fw.stats().requests, fw.stats().completed), (0, 0, 0))

    def test_references_charged_once_in_coding_order(self):
        fw = self.fw
        stream = encode("libx264", 6, "-bf", "2", "-g", "10", "-x264-params", "b-adapt=0", "-qp", "8")
        fw.feed(stream)
        fw.open(1, end=True)
        types = []
        for n in range(6):
            due = fw.submit()
            if n:
                fw.expect(PICTURE)
            if n == 5:
                self.assertLess(len(fw.shown), 6)
                fw.tick(due - 1)
                fw.quiet()
            fw.tick(due)
            fw.expect(DECODED)
            types.append(fw.get(0x1410))
            stats = fw.stats()
            self.assertEqual(stats.output_bytes, FRAME * len(types))
            self.assertEqual(stats.reference_bytes, FRAME * (2 * types.count(B) + types.count(P)))
        self.assertEqual({I, P, B}, set(types))
        self.assertEqual(fw.stats().input_bytes, len(stream))
        self.assertEqual(fw.stats().remaining_bytes, 0)
        while len(fw.shown) < 6:
            fw.expect(SHOW)
        self.assertEqual([fw.sample(frame, 0, 0)[0] for frame in fw.shown], list(map(level, range(6))))
        self.assertEqual(fw.stats().ready, 6)
        self.assertEqual(fw.picture()[4], 0x666)
        self.assertEqual(fw.stats().completed, 6)


class TimingSettings(unittest.TestCase):
    def test_bound_the_lab_settings(self):
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(decoder.timing_flags(), [])
            os.environ.update(LUMO_AVD_BLOCKS_S="500000", LUMO_AVD_BUS_MB_S="0800")
            self.assertEqual(decoder.timing_flags(), ["-DAVD_BLOCKS_S=500000u", "-DAVD_BUS_MB_S=800u"])
            os.environ["LUMO_AVD_SHARED_MB_S"] = "1800"
            self.assertEqual(decoder.timing_flags()[-1], "-DAVD_SHARED_MB_S=1800u")
            os.environ["LUMO_AVD_SHARED_MB_S"] = "31"
            with self.assertRaises(ValueError):
                decoder.timing_flags()
            del os.environ["LUMO_AVD_SHARED_MB_S"]
            for bad in ("", "0", "-1", "1_000", "10001", "40 -g", "0x80"):
                os.environ["LUMO_AVD_BUS_MB_S"] = bad
                with self.assertRaises(ValueError):
                    decoder.timing_flags()

    def test_absent_unknown_and_torn_reports(self):
        fd = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        self.assertIsNone(board_counters.decoder_activity(fd))
        for seq, version in ((2, b"AVT2"), (3, b"AVT1"), (4, b"AVT1")):
            raw = board_counters.AVD_REPORT.pack(seq, version, 1, 1, 500000, 800, *range(25))
            os.pwrite(fd, raw, board_counters.AVD_OFFSET)
            self.assertEqual(board_counters.decoder_activity(fd) is not None, seq == 4)
        with patch.object(os, "pread", side_effect=[raw, bytes(4)]):
            self.assertIsNone(board_counters.decoder_activity(fd))


if __name__ == "__main__":
    unittest.main()
