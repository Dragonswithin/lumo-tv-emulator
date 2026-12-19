# SPDX-License-Identifier: GPL-2.0-or-later
"""Synthetic evidence for the HDMI checks. No physical displays or guest images."""

from dataclasses import replace
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from sim import hdmi, sx7a_signals as signals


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
