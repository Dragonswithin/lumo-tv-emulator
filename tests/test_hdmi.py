# SPDX-License-Identifier: GPL-2.0-or-later
"""Synthetic evidence for the HDMI checks. No physical displays or guest images."""

from dataclasses import replace
from fractions import Fraction
import os
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from sim import hdmi, media, sx7a_cables as cables, sx7a_signals as signals


class LinkBudget(unittest.TestCase):
    def setUp(self):
        self.caps = dict(vic=(1 << 97) | (1 << 1), y420=1 << 97, clock=600, scdc=True,
                         y444=True, y422=True, rgb10=True, y444_10=True, y420_10=True)
        self.rgb, self.sub, self.full, self.half = (
            signals.Signal(signals.TIMINGS[97], color=i) for i in range(4))

    def test_character_rates_and_available_encodings(self):
        for port, choices in enumerate(signals.SOURCES):
            colors = {s.color for s in choices.values() if s.mode.code == 97}
            self.assertEqual(colors, {0, 1, 2, 3} if not port else {3})
        self.assertEqual(self.rgb.tmds, 594_000_000)
        self.assertEqual(self.rgb.character_rate(10), 742_500_000)
        self.assertEqual(self.full.character_rate(10), 742_500_000)
        self.assertEqual(self.sub.character_rate(10), 594_000_000)
        self.assertEqual(self.half.character_rate(10), 371_250_000)
        fractional = replace(self.half, alternate=True)
        self.assertEqual(fractional.character_rate(10), Fraction(371_250_000_000, 1001))
        with self.assertRaises(ValueError):
            self.rgb.character_rate(9)

    def test_depth_and_hdr_are_independent_of_timing(self):
        self.assertEqual(self.rgb.offer(self.caps), "Advertised")
        self.assertEqual(self.rgb.offer(self.caps, depth=10), "Forced · 600 MHz EDID limit")
        self.assertEqual(self.sub.offer(self.caps, depth=10), "4:2:2 packing fits")
        self.assertEqual(self.half.offer(self.caps, depth=10), "Advertised")
        no_scdc = dict(self.caps, scdc=False)
        self.assertEqual(self.half.offer(no_scdc), "Advertised")
        self.assertEqual(self.half.offer(no_scdc, depth=10), "Forced · No SCDC in EDID")
        hdr = dict(self.caps, pq=True, hdr_type1=True, y420_10=False)
        self.assertEqual(self.half.offer(hdr, depth=10), "10-bit depth unconfirmed")
        self.assertIn("HDR in EDID  PQ, type 1", self.half.link_report(hdr))
        self.assertEqual(self.full.offer(dict(hdr, y444=False)), "Forced · Encoding absent from EDID")
        self.assertEqual(self.half.offer(dict(hdr, y420=0)), "Forced · Mode absent from EDID")
        self.assertEqual(signals.Signal(signals.TIMINGS[1]).offer(hdr, depth=10), "VIC 1 is 8-bit only")

    def test_ddc_reports_keep_per_port_flags_and_hide_partial_updates(self):
        with media.trial_disk("test", 256) as fd:
            for offset, tag, flags in ((0, 5, 0x5812), (64, 3, 0x2202), (128, 2, 0x7fff)):
                end = tag if offset < 128 else tag + 1
                os.pwrite(fd, cables.DDC_REPORT.pack(tag, flags, 600, *([0] * 12), end), offset)
            main, converter = (cables.capabilities(fd, offset) for offset in (0, 64))
            for key in ("pq", "hdr_type1", "rgb10", "y444_10"):
                self.assertTrue(main[key] and not converter[key])
            for key in ("hlg", "y420_10"):
                self.assertTrue(converter[key] and not main[key])
            self.assertIsNone(cables.capabilities(fd, 128))


class Checks(unittest.TestCase):
    def test_plans_follow_each_socket(self):
        for i, menu in enumerate(signals.SOURCES):
            with self.subTest(port=i + 1):
                formats = hdmi.cases(i, "formats")
                self.assertEqual({s.word for s in formats}, set(menu))
                timings = hdmi.cases(i, "timings")
                keys = {(s.mode.code, s.alternate) for s in formats}
                self.assertEqual({(s.mode.code, s.alternate) for s in timings}, keys)
                self.assertEqual(len(timings), len(keys))
                self.assertTrue(set(hdmi.cases(i, "quick")) <= set(timings))
                self.assertTrue(set(hdmi.cases(i, "chroma")) <= set(formats))
                self.assertEqual(len(hdmi.cases(i, "quick")), 8)
        for port, plan in ((-1, "quick"), (5, "quick"), (False, "quick"), (0, "unknown")):
            with self.assertRaises(ValueError):
                hdmi.cases(port, plan)

    def test_guest_and_busy_bench_cannot_be_driven(self):
        for board in (SimpleNamespace(driver=False), SimpleNamespace(driver=True, standby=True),
                      SimpleNamespace(driver=True, standby=False, screen_off=True)):
            with self.assertRaises(ValueError):
                hdmi.Sweep(board, 0, "quick")

    def setUp(self):
        self.board = SimpleNamespace(standby=False, screen_off=False, monitor=Mock())
        self.wire = dict(devices=[signals.DEFAULT] * 5, clock=[True] * 5, sampled=[True] * 5,
                         route="main", active=1, cadence=dict(ns=hdmi.MEASURE_NS, observed=16, hz=60),
                         avi=dict(valid=True, color=0, vic=16, aspect=2, repeat=0))

    def test_evidence_is_independent(self):
        with patch.object(signals, "pattern_sampling", return_value="4:4:4"):
            reading = hdmi.read(self.board, 0, self.wire, released=True)
            self.assertFalse(reading.failures)
            self.assertEqual(reading.offer, "EDID unavailable")
            for field, value, stage in (("clock", False, "clock"), ("rate", 59.94, "timing"),
                                        ("sampled", False, "read"), ("routed", False, "route"),
                                        ("sampling", "4:2:2", "detail"), ("released", False, "unplug")):
                self.assertEqual(replace(reading, **{field: value}).failures, (stage,))
            self.wire["avi"]["vic"] = 0
            self.wire["cadence"]["ns"] -= 1
            self.assertEqual(hdmi.read(self.board, 0, self.wire).failures, ("timing", "AVI"))

    def test_stale_or_missing_picture_and_converter_read(self):
        other = hdmi.read(self.board, 4, self.wire)
        self.assertFalse(other.routed)
        self.assertIsNone(other.rate)
        self.board.monitor.read.assert_not_called()
        self.wire.update(route="converter", active=5, converter_status=dict(valid=True, status_read=False))
        self.board.monitor.read.return_value = None
        self.assertEqual(hdmi.read(self.board, 4, self.wire).failures, ("converter", "detail"))
        self.wire["converter_status"]["status_read"] = True
        self.assertEqual(hdmi.read(self.board, 4, self.wire).failures, ("detail",))
        self.wire["devices"][4] = 0
        with self.assertRaises(ValueError):
            hdmi.read(self.board, 4, self.wire)

    def test_current_signal_before_route_and_during_switch(self):
        self.wire.pop("active")
        self.wire["receiver"] = dict(port=1, cadence=self.wire.pop("cadence"), avi=self.wire.pop("avi"))
        self.assertEqual(hdmi.read(self.board, 0, self.wire).failures, ("route", "detail"))
        self.assertIsNone(hdmi.read(self.board, 1, self.wire).rate)
        self.assertFalse(hdmi.read(self.board, 1, self.wire).packet)
        self.wire["converter"] = dict(port=5, cadence=self.wire["receiver"]["cadence"])
        self.assertEqual(hdmi.read(self.board, 4, self.wire).rate, 60)
        self.board.monitor.read.assert_not_called()
