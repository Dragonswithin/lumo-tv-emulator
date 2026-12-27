# SPDX-License-Identifier: GPL-2.0-or-later
"""Read small synthetic M60 mixer histories without running a guest."""
from dataclasses import replace
import os
import unittest
from unittest.mock import patch

from sim import board_monitor, media, sx7a_latches as latches, sx7a_timing as timing


class LayerTiming(unittest.TestCase):
    def setUp(self):
        self.video = self.enterContext(media.trial_disk("sx7video", 1 << 20))

    def put(self, number, *, overlay=True, rate=60000, edge=None, skipped=0,
            segment=1, address=None, ns=None):
        bank = latches.BASE + (latches.BANK if overlay else 0)
        if edge is None:
            edge = 2 * number
        if ns is None:
            ns = (edge * 10**12 + rate - 1) // rate
        row = latches.ROW.pack(ns, (number * 4 & latches.MASK) | (2 if overlay else 1),
                               address or 0x2cf00000 + number % 3 * 3686400,
                               0x050002d0 if overlay else 0x07800438, 0x0f000870 if overlay else 0x07800438,
                               5120 if overlay else 7680, rate if overlay else latches.MENU | rate,
                               segment, edge & latches.MASK, skipped)
        at = bank + latches.HEADER.size + (number - 1) % latches.CAPACITY * len(row)
        os.pwrite(self.video, row, at)
        head = latches.HEADER.pack(b"LAT1", number * 2 & latches.MASK, number)
        os.pwrite(self.video, head, bank)
        return head

    def test_slice_excludes_idle_before_key_and_keeps_stalls(self):
        self.put(1, edge=1)
        before = latches.read(self.video, secondary=True)
        for i, edge in enumerate((601, 603, 605, 608, 612, 619), 2):
            self.put(i, edge=edge, skipped=2 if i >= 6 else 0)
        after = latches.read(self.video, secondary=True)
        pages = after.since(before)
        self.assertEqual(after.since(after), ())
        self.assertEqual(len(pages), 6)
        self.assertEqual(pages[0].source, (1280, 720))
        self.assertEqual(pages[0].target, (3840, 2160))
        self.assertEqual(pages[0].stride, 5120)
        stats = latches.measure(pages)
        self.assertEqual(stats.edges, (2, 2, 3, 4, 7))
        self.assertEqual(stats.skipped, 2)
        self.assertEqual(max(stats.gaps_ns), 116666667)
        self.assertAlmostEqual(stats.rate, 5 / .3)
        self.assertIsNone(latches.measure(pages[:1]).rate)
        self.assertIsNone(latches.measure(()).rate)

    def test_clocks_same_address_and_breaks(self):
        for i in range(1, 5):
            self.put(i, overlay=False, rate=59947, address=0x25700000)
            self.put(i, edge=i * 4, rate=120000)
        menu = latches.read(self.video)
        video = latches.read(self.video, secondary=True)
        self.assertTrue(menu.pages[-1].menu)
        self.assertFalse(video.pages[-1].menu)
        self.assertEqual(latches.measure(menu.pages).repeated, 3)
        self.assertAlmostEqual(latches.measure(menu.pages).rate, 29.9735, places=5)
        self.assertEqual(latches.measure(video.pages).edges, (4, 4, 4))
        self.assertEqual(latches.measure(video.pages).rate, 30)
        with self.assertRaises(ValueError):
            menu.since(video)
        self.put(5, segment=2, rate=60000, edge=17)
        self.put(6, segment=3, rate=60000, edge=18)
        stats = latches.measure(latches.read(self.video, secondary=True).pages)
        self.assertEqual((stats.breaks, stats.edges), (2, (4, 4, 4)))

    def test_wrap_and_overwrite(self):
        # The numerical page generation and 32-bit counter fields can wrap
        # at a different time from the physical ring.
        start = (1 << 31) - 2
        for n in range(start, start + 5):
            self.put(n)
        wrapped = latches.read(self.video, secondary=True, limit=5)
        self.assertEqual(wrapped.total, start + 4)
        self.assertEqual([p.generation for p in wrapped.pages[-3:]], [0, 1, 2])
        self.assertEqual(latches.measure(wrapped.pages).edges, (2,) * 4)
        for n in range(start + 5, start + 5 + latches.CAPACITY):
            self.put(n)
        latest = latches.read(self.video, secondary=True)
        self.assertEqual(len(latest.pages), latches.CAPACITY)
        self.assertEqual(len(latches.measure(latest.pages).edges), latches.CAPACITY - 1)
        with self.assertRaisesRegex(ValueError, "left the history"):
            latest.since(wrapped)
        with self.assertRaisesRegex(ValueError, "reset"):
            wrapped.since(latest)
        with self.assertRaisesRegex(ValueError, "boot"):
            latest.since(replace(latest, pages=(wrapped.pages[0],)))

    def test_busy_header_torn_copy_short_and_older_engine(self):
        self.assertIsNone(latches.read(self.video))
        bank = latches.BASE + latches.BANK
        first = self.put(1)
        old = os.pread(self.video, latches.ROW.size, bank + latches.HEADER.size)
        second = self.put(2)
        busy = latches.HEADER.pack(b"LAT1", 3, 2)
        os.pwrite(self.video, busy, bank)
        self.assertIsNone(latches.read(self.video, secondary=True))
        for changed in (second, busy):
            with patch.object(os, "pread", side_effect=[first, old, changed] * 3):
                self.assertIsNone(latches.read(self.video, secondary=True))
        with patch.object(os, "pread", side_effect=[first, old, second, first, old, first]):
            self.assertEqual(latches.read(self.video, secondary=True).total, 1)
        with patch.object(os, "pread", side_effect=[first, old[:-1]] * 3):
            self.assertIsNone(latches.read(self.video, secondary=True))
        os.pwrite(self.video, second, bank)
        os.pwrite(self.video, old, bank + latches.HEADER.size + latches.ROW.size)
        self.assertIsNone(latches.read(self.video, secondary=True))

    def test_corrupt_history_is_not_counted(self):
        for i in range(1, 4):
            self.put(i)
        trace = latches.read(self.video, secondary=True)
        a, b, c = trace.pages
        for invalid in (c, replace(b, edge=a.edge), replace(b, skipped=2),
                        replace(b, millihz=120000), replace(b, ns=a.ns)):
            with self.assertRaises(ValueError):
                latches.measure((a, invalid))
            self.assertFalse(latches.lines(replace(trace, pages=(a, invalid))))

    def test_board_summary_excludes_addresses(self):
        self.put(1)
        self.put(2)
        self.put(3, edge=7)
        self.put(1, overlay=False)
        histories = tuple(latches.read(self.video, secondary=layer) for layer in (False, True))
        data = dict(timing=timing.read(self.video), latches=histories)
        lines = board_monitor.describe("display", data, ())
        self.assertIn("Primary latches  1", lines)
        self.assertIn("Overlay latches  3", lines)
        self.assertIn("Last source    1280 × 720", lines)
        self.assertIn("Last target    3840 × 2160", lines)
        self.assertIn("Edges 1/2/3/4/5+  0/1/1/0/0", lines)
        self.assertIn("95th / max     50.00 / 50.00 ms", lines)
        self.assertNotIn("2cf00000", "".join(lines))
        self.assertFalse(latches.lines(None))
