# SPDX-License-Identifier: GPL-2.0-or-later
"""Model the independent mixer, panel and CPU interrupt observations."""

from dataclasses import replace
import os
import unittest

from sim import board_monitor, media, sx7a_timing as timing


class TimingTest(unittest.TestCase):
    def setUp(self):
        self.video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        values = [40, 31, 2, 700, 0, 0, 23, 31, 0, 0, 0, 0, 0, 0, 18, 25, 0, 0, 0, 0,
                  250, 4, 2, 12, 23, 3, 4, 441, 6, 17, 8, 0, 2, 1, 1, 31, 6, 2, 31, 0,
                  11, 3, 4, 5, 200, 290, 6, 100]
        os.pwrite(self.video, timing.REPORT.pack(*values), timing.OFFSET)

    def test_private_media_counters(self):
        def panel():
            return board_monitor.describe("media", dict(media=board_monitor.media_activity(self.video)), ())

        self.assertEqual(panel().count("No counter report"), 2)
        report = board_monitor.MEDIA
        os.pwrite(self.video, report.pack(1, *range(18)), 0x6600)
        self.assertEqual(board_monitor.media_activity(self.video), {})
        os.pwrite(self.video, report.pack(board_monitor.MEDIA_V1, 100, 200, 80, 70, 62, *range(12), 120), 0x6600)
        self.assertEqual(panel().count("No counter report"), 1)
        os.pwrite(self.video, report.pack(board_monitor.MEDIA_V1, 12, 15, 14, 3, 1, *range(12), 0), 0x6680)
        stats = board_monitor.media_activity(self.video)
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

    def test_unanswered_i2c_by_bus_and_direction(self):
        self.assertEqual(board_monitor.missing_starts(self.video), ())
        os.pwrite(self.video, bytes(range(16)), 0x6ff0)
        address = 0x44
        for bus, master in enumerate((1, 2, 3, 0)):
            at = 0x7000 + master * 1024 + 8 * address
            os.pwrite(self.video, bytes([bus + 1, 0, 0, 0, 9 - bus, 0, 0, 0]), at)
        self.assertEqual(board_monitor.missing_starts(self.video),
                         tuple((i, address, i + 1, 9 - i) for i in range(4)))
        media.erase(self.video, "sx7video", 1 << 20)
        self.assertEqual(board_monitor.missing_starts(self.video), ())

    def test_timing_lines_separate_sources_from_shared_irq(self):
        lines = board_monitor.describe("display", {"timing": timing.read(self.video)}, ())
        self.assertIn("Source 2 up/ack 23/18", lines)
        self.assertIn("CPU accepted   23", lines)
        self.assertIn("IRQ rises      31", lines)
        self.assertIn("Panel edges    23", lines)
        self.assertIn("Panel clears   17", lines)
        self.assertIn("Panel skipped  3", lines)

    def test_panel_activity_before_mixer(self):
        os.pwrite(self.video, bytes(24 * 4), timing.OFFSET)
        os.pwrite(self.video, bytes(16 * 4), timing.OFFSET + 32 * 4)
        lines = board_monitor.describe("display", {"timing": timing.read(self.video)}, ())
        self.assertIn("Panel clears   17", lines)
        self.assertIn("CPU accepted   0", lines)
