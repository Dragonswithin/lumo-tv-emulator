# SPDX-License-Identifier: GPL-2.0-or-later
"""Model the independent mixer, panel and CPU interrupt observations.

Each test writes the reports of the device models and, where needed, raster
registers into anonymous files, then checks what sim/sx7a_timing.py reads
and how sim/board_monitor.py words it. Torn, missing and older reports must
not turn into a value.
"""

from dataclasses import replace
import os
import struct
import unittest
from unittest.mock import patch

from sim import board_counters, board_monitor, events, media, sx7a_timing as timing


class TimingTest(unittest.TestCase):
    def setUp(self):
        self.video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        values = [40, 31, 2, 700, 0, 0, 23, 31, 0, 0, 0, 0, 0, 0, 18, 25, 0, 0, 0, 0,
                  250, 4, 2, 12, 23, 3, 4, 441, 6, 17, 8, 0, 2, 1, 1, 31, 6, 2, 31, 0,
                  11, 3, 4, 5, 200, 290, 6, 100, 294, 0, 0, 0, 0]
        os.pwrite(self.video, timing.REPORT.pack(*values), timing.OFFSET)

    def test_private_media_counters(self):
        def panel():
            return board_monitor.describe("media", dict(media=board_counters.media_activity(self.video)), ())

        self.assertEqual(panel().count("No counter report"), 2)
        report = board_counters.MEDIA
        os.pwrite(self.video, report.pack(1, *range(18)), 0x6600)
        self.assertEqual(board_counters.media_activity(self.video), {})
        os.pwrite(self.video, report.pack(board_counters.MEDIA_V1, 100, 200, 80, 70, 62, *range(12), 120), 0x6600)
        self.assertEqual(panel().count("No counter report"), 1)
        os.pwrite(self.video, report.pack(board_counters.MEDIA_V1, 12, 15, 14, 3, 1, *range(12), 0), 0x6680)
        stats = board_counters.media_activity(self.video)
        self.assertEqual(stats["display"].raises, 100)
        self.assertEqual(stats["display"].ports, ())
        self.assertEqual(stats["display"].coalesced, 120)
        self.assertIn("Coalesced     120", panel())
        self.assertNotIn("Coalesced     0", panel())
        self.assertEqual(stats["av"].timer_clears, 14)
        self.assertEqual(stats["av"].ports[2], (8, 9, 10, 11))
        self.assertIn("Inbox reads   3", panel())
        self.assertIn("Port 2   4 / 5 / 6", panel())
        self.assertIn("Replaced      11", panel())

    def test_accepted_interrupts_of_every_arm_line(self):
        def show():
            return board_monitor.describe("arm", dict(arm_interrupts=board_counters.arm_interrupts(self.video),
                                                      timing=timing.read(self.video)), ())

        self.assertEqual(show(), ["Board time    0.700 s", "", "No interrupts accepted"])
        # Neighbors in the page belong to other reports.
        os.pwrite(self.video, struct.pack("<I", 7), 0x9000 - 4)
        os.pwrite(self.video, struct.pack("<I", 7), 0x9000 + 4 * 192)
        for line, count in ((2, 5), (116, 1234567), (191, 1)):
            os.pwrite(self.video, struct.pack("<I", count), 0x9000 + 4 * line)
        self.assertEqual(board_counters.arm_interrupts(self.video), {2: 5, 116: 1234567, 191: 1})
        self.assertEqual(show()[2:], ["  2  Core signal 2                5",
                                      "116  Mixer                1,234,567",
                                      "191  Not modeled                  1"])
        short = self.enterContext(media.trial_disk("sx7video", 0x9000 + 4 * 191))
        with self.assertRaises(ValueError):
            board_counters.arm_interrupts(short)

    def test_sources_are_not_cpu_interrupt_counts(self):
        report = timing.read(self.video)
        self.assertEqual(report.raised[2:4], (23, 31))
        self.assertEqual(report.cleared[2:4], (18, 25))
        self.assertEqual(report.irq.accepted, 23)
        self.assertEqual(report.irq.masked, 6)
        self.assertEqual(report.pulses, 31)
        self.assertEqual(report.panel.capture_mmio, 8)
        self.assertEqual((report.ms, report.panel.ms), (700, 441))

    def test_mask_interval_needs_unambiguous_times(self):
        report = timing.read(self.video)
        self.assertTrue(report.first_flip_while_masked)
        for timestamp in (0, 199, 200, 290, 291):
            self.assertFalse(replace(report, first_ms=timestamp).first_flip_while_masked)
        for changes in (dict(disables=0), dict(disabled_pulses=0), dict(resume_ms=0)):
            self.assertFalse(replace(report, irq=replace(report.irq, **changes)).first_flip_while_masked)
        masked = replace(report.irq, enabled=False, resume_ms=0, enables=1)
        self.assertTrue(replace(report, irq=masked).first_flip_while_masked)
        self.assertFalse(replace(report, irq=replace(masked, disables=2)).first_flip_while_masked)

    def test_short_report(self):
        short = self.enterContext(media.trial_disk("sx7video", timing.OFFSET + timing.REPORT.size - 1))
        with self.assertRaises(ValueError):
            timing.read(short)

    def test_output_geometry_requires_two_matching_valid_samples(self):
        bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))
        self.assertIsNone(timing.read(self.video).raster)
        self.assertIsNone(timing.read(self.video, bus).raster)
        first = timing.RASTER.pack(4640, 2200, 3840, 2160)
        second = timing.RASTER.pack(2200, 1125, 1920, 1080)
        with patch.object(os, "pread", side_effect=(first, second)):
            self.assertIsNone(timing.raster(bus))
        for raw in (first, second, timing.RASTER.pack(1920, 1125, 1920, 1080)):
            os.pwrite(bus, raw, timing.RASTER_AT)
            frame = timing.read(self.video, bus)
            if raw in (first, second):
                self.assertEqual(frame.raster, timing.Raster(*timing.RASTER.unpack(raw)))
                lines = board_monitor.describe("display", dict(timing=frame), ())
                self.assertIn("Active area    " + frame.raster.active, lines)
                self.assertIn("Mixer total    " + frame.raster.total, lines)
                self.assertIn("Panel clock    60 Hz · provisional", lines)
            else:
                self.assertIsNone(frame.raster)

    def test_panel_pll_reference_is_independent_of_geometry_and_output_clock(self):
        bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))
        early = timing.RASTER.pack(4640, 2200, 3840, 2160)
        os.pwrite(bus, early, timing.RASTER_AT)
        raw = timing.PANEL_TIMING.pack(2207, 1120)
        os.pwrite(bus, raw, 0x09a00808)
        for code, mhz in ((1, "594"), (9, "297"), (17, "148.5"), (31, "148.5")):
            os.pwrite(bus, bytes([0xe2 if code == 31 else 98]), 0x0500e87b)
            os.pwrite(bus, bytes([code]), 0x0500e892)
            frame = timing.read(self.video, bus)
            lines = board_monitor.describe("display", dict(timing=frame), ())
            self.assertIn("PLL base       " + mhz + " MHz", lines)
            self.assertIn("Active area    3840 × 2160", lines)
            self.assertIn("Mixer total    4640 × 2200", lines)
            self.assertIn("Panel total    2208 × 1121", lines)
            self.assertIn("Panel clock    60 Hz · provisional", lines)
        # Drop only the field that changed, or an unrecognized frequency family.
        os.pwrite(bus, bytes([28]), timing.PLL_AT)
        self.assertEqual(timing._panel_settings(bus), ((2208, 1121), None))
        first, second = timing.PLL.pack(98, 1), timing.PLL.pack(98, 17)
        with patch.object(os, "pread", side_effect=(raw, first, raw, second)):
            self.assertEqual(timing._panel_settings(bus), ((2208, 1121), None))
        changed = timing.PANEL_TIMING.pack(2207, 1334)
        with patch.object(os, "pread", side_effect=(raw, second, changed, second)):
            self.assertEqual(timing._panel_settings(bus), (None, 148_500_000))
        with patch.object(os, "pread", side_effect=(raw[:2], second[:5])):
            self.assertEqual(timing._panel_settings(bus), (None, None))

    def test_processor_and_panel_hz_come_from_the_last_edge(self):
        def display():
            frame = timing.read(self.video)
            return board_monitor.describe("display", dict(timing=frame), ())

        def rates(processor, panel):
            os.pwrite(self.video, timing.RATES.pack(0, 0, processor, panel), timing.RATES_AT)

        self.assertEqual(timing.read(self.video).panel.panel_millihz, 0)
        self.assertFalse(any("clock" in row for row in display()))
        for processor, panel in ((23999, 48005), (120000, 120072)):
            rates(processor, panel)
            lines = display()
            self.assertIn(f"Processor A    {processor / 1000:.3f} Hz", lines)
            self.assertIn(f"Panel clock    {panel / 1000:.3f} Hz", lines)
        rates(0, 60000)
        self.assertIn("Panel clock    60 Hz · provisional", display())
        self.assertFalse(any("Processor A" in row for row in display()))

    def test_mixer_rasters_have_rates_of_their_own(self):
        def rates(picture, menu):
            os.pwrite(self.video, timing.RATES.pack(picture, menu, 0, 0), timing.RATES_AT)
            frame = timing.read(self.video)
            self.assertEqual((frame.picture_millihz, frame.menu_millihz), (picture, menu))
            lines = board_monitor.describe("display", dict(timing=frame), ())
            return [row for row in lines if row.startswith(("Picture mixer", "Menu layer"))]

        self.assertEqual(rates(0, 0), [])
        # Without its own raster the menu layer uses the picture's frames.
        self.assertEqual(rates(60000, 0), ["Picture mixer  60.000 Hz"])
        self.assertEqual(rates(48005, 59947), ["Picture mixer  48.005 Hz", "Menu layer     59.947 Hz"])
        short = self.enterContext(media.trial_disk("sx7video", timing.RATES_AT + 4))
        os.pwrite(short, os.pread(self.video, timing.RATES_AT, 0), 0)
        self.assertEqual(timing.read(short).picture_millihz, 0)

    def test_first_frames_keep_arm_and_controller_times_separate(self):
        at = timing.STARTUP_AT
        slot = timing.STARTUP
        self.assertIsNone(timing.read(self.video).primary)
        # All these flips and the unmask fall in the same millisecond.
        os.pwrite(self.video, struct.pack("<I", 290), timing.OFFSET + 20 * 4)
        os.pwrite(self.video, struct.pack("<I", 900_000), timing.OFFSET + 49 * 4)
        os.pwrite(self.video, timing.INTERVAL.pack(*([0] * 10), b"MSK1"),
                  timing.OFFSET + timing.REPORT.size)
        ticks = 50 * board_monitor.CLOCK_HZ
        os.pwrite(self.video, slot.pack(b"FST1", 0, 100_000_000, 0), at + slot.size)
        os.pwrite(self.video, slot.pack(b"FST1", 2, 6_500_000_000, ticks), at + 16 * slot.size)
        for phase, ns in ((2, 290_905_000), (1, 290_839_000)):
            os.pwrite(self.video, slot.pack(b"FST1", phase, ns, ticks - 1), at)
            frame = timing.read(self.video)
            self.assertEqual(frame.primary, timing.FirstFrame(0, phase, ns, ticks - 1))
            self.assertEqual(frame.first_flip_while_masked, phase == 1)
        self.assertEqual(frame.startup[-1].label, "HDMI 5 route")
        lines = board_monitor.describe("startup", dict(timing=frame), ())
        self.assertEqual([line.split() for line in lines[2:5]],
                         [["Full", "overlay", "0.100", "—"], ["Primary", "flip", "0.291", "50.000"],
                          ["HDMI", "5", "route", "6.500", "50.000"]])
        self.assertIn("Primary flip   while masked", lines)
        self.assertIn("From unmask    -0.061 ms ARM", lines)
        self.assertEqual(board_monitor.describe("startup", dict(standby=True), ()), ["Standby · see Last boot"])

    def test_profile_ready_can_precede_lock_or_have_no_cable(self):
        slot = timing.STARTUP
        for index, seconds in ((2, 20), (17, 12), (21, 10)):
            row = slot.pack(b"FST1", 2, seconds * 10**9, (seconds + 1) * board_monitor.CLOCK_HZ)
            os.pwrite(self.video, row, timing.STARTUP_AT + index * slot.size)
        frame = timing.read(self.video)
        self.assertIsNone(frame.primary)
        lines = board_monitor.describe("startup", dict(timing=frame), ())
        self.assertEqual([line.split() for line in lines if line.startswith("HDMI")],
                         [["HDMI", "5", "EDID", "10.000", "11.000"],
                          ["HDMI", "1", "EDID", "12.000", "13.000"],
                          ["HDMI", "1", "lock", "20.000", "21.000"]])

    def test_unpublished_startup_frames_do_not_hide_completed_rows(self):
        pack = timing.STARTUP.pack
        first = pack(b"FST1", 1, 123, 456)
        second = pack(b"FST1", 2, 0, 0)
        invalid = pack(b"FST1", 3, 123, 456) + pack(b"FST2", 0, 123, 456)
        raw = (first + second + invalid).ljust(timing.STARTUP.size * len(timing.STARTUP_LABELS), b"\0")
        with patch.object(os, "pread", side_effect=(raw, bytes(len(first)) + second)):
            self.assertEqual(timing._first_frames(self.video), (timing.FirstFrame(1, 2, 0, 0),))
        with patch.object(os, "pread", return_value=raw[:-1]):
            self.assertEqual(timing._first_frames(self.video), ())
        os.pwrite(self.video, raw, timing.STARTUP_AT)
        self.assertEqual(len(timing.read(self.video).startup), 2)
        media.erase(self.video, "sx7video", 1 << 20)
        self.assertFalse(timing.read(self.video).startup)

    def test_submillisecond_ack_with_and_without_new_edges(self):
        report = timing.read(self.video)
        self.assertIsNone(report.irq.unmask_to_ack_ns)
        for before, after, edges in ((290, 291, 2), (0xffffffff, 0, 0)):
            stamps = struct.pack("<8I", before, 6, 100, after, 999999, 111111, edges, 1)
            os.pwrite(self.video, stamps, timing.OFFSET + 45 * 4)
            frame = timing.read(self.video)
            self.assertEqual(frame.irq.unmask_to_ack_ns, 111112)
            lines = board_monitor.describe("display", dict(timing=frame), ())
            self.assertIn("Unmask to ack  111.112 µs", lines)
            self.assertIn(f"New IRQ rises  {edges} before ack", lines)

    def test_ack_during_read_never_combines_two_clock_samples(self):
        # A single read can see the old timestamp and the new ready flag.
        # Interpreting this as a clock wrap would add nearly 50 days.
        stamps = struct.pack("<5I", 294, 100, 200, 1, 1)
        os.pwrite(self.video, stamps, timing.OFFSET + 48 * 4)
        size = timing.REPORT.size + timing.INTERVAL.size
        stable = os.pread(self.video, size, timing.OFFSET)
        partial = bytearray(stable)
        struct.pack_into("<I", partial, 48 * 4, 0)
        with patch.object(os, "pread", side_effect=(partial, stable[timing.STAMP_OFFSET:], b"")):
            frame = timing.read(self.video)
        self.assertIsNone(frame.irq.unmask_to_ack_ns)
        self.assertFalse(any("Unmask to ack" in line for line in
                             board_monitor.describe("display", dict(timing=frame), ())))
        self.assertEqual(timing.read(self.video).irq.unmask_to_ack_ns, 4_000_100)

    def test_unpublished_ack_does_not_fall_back_to_old_milliseconds(self):
        # A prior engine has only a millisecond stamp. A current engine
        # identifies itself at unmask, before the first acknowledgment.
        def lines():
            return board_monitor.describe("display", dict(timing=timing.read(self.video)), ())

        self.assertIn("Unmask to ack  4 ms", lines())
        os.pwrite(self.video, b"MSK1", timing.OFFSET + timing.REPORT.size + timing.INTERVAL.size - 4)
        self.assertFalse(any("Unmask to ack" in line for line in lines()))

    def test_mask_interval_uses_counter_deltas_and_separate_locks(self):
        self.assertIsNone(timing.read(self.video).interval)
        fields = (6, 2, 5, 4, 1, 2, 3, 1, 4 | 16 | 32 | 64, 175000)
        pos = timing.OFFSET + timing.REPORT.size
        os.pwrite(self.video, timing.INTERVAL.pack(*fields, b"\0" * 4), pos)
        self.assertIsNone(timing.read(self.video).interval)
        os.pwrite(self.video, timing.INTERVAL.pack(*fields, b"MSK1"), pos)
        frame = timing.read(self.video)
        self.assertEqual(frame.interval, timing.MaskInterval(*fields[:-1], 89_825_000))
        lines = board_monitor.describe("display", dict(timing=frame), ())
        for line in ("ARM duration   89.825 ms", "Panel edges    4", "HDMI at mask   1 locked",
                     "At unmask      4 read, 5 read", "Mixer edges    6", "Panel clears   3"):
            self.assertIn(line, lines)
        # Wrap the whole-millisecond count without borrowing a display timestamp.
        os.pwrite(self.video, struct.pack("<2I", 0xffffffff, 0), timing.OFFSET + 44 * 4)
        self.assertEqual(timing.read(self.video).interval.duration_ns, 825_000)
        short = self.enterContext(media.trial_disk("sx7video", pos))
        self.assertIsNone(timing.read(short).interval)

    def test_private_timer_acks_show_boot_and_mask_even_without_a_flip(self):
        high = 1 << 31
        os.pwrite(self.video, struct.pack("<4I", high | 1200, high, 25, 6), 0x1000)
        frame = timing.read(self.video)
        self.assertEqual(frame.private_acks, (1200, 0, 25, 6))
        self.assertFalse(frame.primary)
        waiting = replace(frame, irq=replace(frame.irq, enabled=False, resume_ms=0))
        lines = board_monitor.describe("startup", dict(timing=waiting), ())
        self.assertIn("IRQ 116 still masked", lines)
        self.assertEqual(next(line for line in lines if line.startswith("0 ")).split(), ["0", "1,200", "—"])

        # Do not interpret a baseline or partial publication as four zero deltas.
        base = timing.OFFSET + timing.REPORT.size
        os.pwrite(self.video, timing.INTERVAL.pack(*([0] * 10), b"MSK1"), base)
        os.pwrite(self.video, struct.pack("<4I", high | 5, high, 1, high), 0x6b30)
        self.assertFalse(timing.read(self.video).interval.private_acks)
        os.pwrite(self.video, struct.pack("<I", high | 1), 0x6b38)
        frame = timing.read(self.video)
        self.assertEqual(frame.interval.private_acks, (5, 0, 1, 0))
        lines = board_monitor.describe("startup", dict(timing=frame), ())
        self.assertIn("Mask length    0.090 s ARM", lines)
        self.assertEqual(next(line for line in lines if line.startswith("0 ")).split(), ["0", "1,200", "5"])
        self.assertEqual(next(line for line in lines if line.startswith("1 ")).split(), ["1", "0", "0"])

    def test_masked_pulses_can_see_a_lock_between_unlocked_endpoints(self):
        base = timing.OFFSET + timing.REPORT.size
        os.pwrite(self.video, timing.INTERVAL.pack(6, *([0] * 9), b"MSK1"), base)
        self.assertIsNone(timing.read(self.video).interval.receivers)

        def observe(total, locks, matches):
            raw = timing.RECEIVERS.pack(b"RXI1", total, *locks, *matches)
            os.pwrite(self.video, raw, timing.RECEIVERS_AT)
            frame = timing.read(self.video)
            lines = board_monitor.describe("display", dict(timing=frame), ())
            return frame.interval, lines

        locks = (3, 0, 0, 2, 6)
        matches = (2, 0, 0, 0, 4)
        interval, lines = observe(6, locks, matches)
        self.assertEqual((interval.before, interval.after), (0, 0))
        self.assertEqual(interval.receivers, tuple(zip(locks, matches)))
        self.assertIn("HDMI 4      2 / 0", lines)
        self.assertIn("HDMI 5      6 / 4", lines)
        empty = (0,) * 5
        self.assertIn("No lock at sampled pulses", observe(6, empty, empty)[1])
        for total, counts, reads in ((5, locks, matches), (6, empty, matches),
                                     (6, (3, 2, 0, 2, 1), empty), (6, (0, 0, 0, 0, 7), empty)):
            interval, lines = observe(total, counts, reads)
            self.assertIsNone(interval.receivers)
            self.assertNotIn("Masked IRQ samples", lines)

    def test_new_unanswered_directions_only(self):
        changes = events.Changes()
        self.assertIn("i2c-1 0x44 W", changes.unanswered([(1, 68, 1, 0)])[0])
        self.assertEqual(changes.unanswered([(1, 68, 9, 0)]), [])
        self.assertEqual(changes.unanswered([(1, 68, 9, 1)]), ["Unanswered I²C request · i2c-1 0x44 R"])
        self.assertEqual(changes.unanswered([]), [])
        self.assertIn("+2 more", changes.unanswered([(i, 68, 1, 1) for i in range(3)])[0])

    def test_unanswered_i2c_by_bus_and_direction(self):
        self.assertEqual(board_counters.missing_starts(self.video), ())
        os.pwrite(self.video, bytes(range(16)), 0x6ff0)
        address = 0x44
        for bus, master in enumerate((1, 2, 3, 0)):
            at = 0x7000 + master * 1024 + 8 * address
            os.pwrite(self.video, bytes([bus + 1, 0, 0, 0, 9 - bus, 0, 0, 0]), at)
        self.assertEqual(board_counters.missing_starts(self.video),
                         tuple((i, address, i + 1, 9 - i) for i in range(4)))
        media.erase(self.video, "sx7video", 1 << 20)
        self.assertEqual(board_counters.missing_starts(self.video), ())

    def test_timing_lines_separate_sources_from_shared_irq(self):
        lines = board_monitor.describe("display", {"timing": timing.read(self.video)}, ())
        self.assertIn("Source 2 up/ack 23/18", lines)
        self.assertIn("CPU accepted   23", lines)
        self.assertIn("IRQ rises      31", lines)
        self.assertIn("First CPU ack  0.100 s", lines)
        self.assertIn("Post-mask ack  0.294 s", lines)
        self.assertIn("Unmask to ack  4 ms", lines)
        os.pwrite(self.video, bytes(4), timing.OFFSET + 48 * 4)
        legacy = board_monitor.describe("display", {"timing": timing.read(self.video)}, ())
        self.assertFalse(any("Unmask to ack" in line for line in legacy))
        self.assertIn("Panel edges    23", lines)
        self.assertIn("Panel clears   17", lines)
        self.assertIn("Panel skipped  3", lines)

    def test_panel_activity_before_mixer(self):
        os.pwrite(self.video, bytes(24 * 4), timing.OFFSET)
        os.pwrite(self.video, bytes(16 * 4), timing.OFFSET + 32 * 4)
        lines = board_monitor.describe("display", {"timing": timing.read(self.video)}, ())
        self.assertIn("Panel clears   17", lines)
        self.assertIn("CPU accepted   0", lines)
