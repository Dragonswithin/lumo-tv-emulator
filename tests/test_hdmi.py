# SPDX-License-Identifier: GPL-2.0-or-later
"""Synthetic evidence for the HDMI checks. No physical displays or guest images."""

from dataclasses import replace
from fractions import Fraction
import os
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from sim import board_monitor, hdmi, media, sx7a_cables as cables, sx7a_format as form, sx7a_signals as signals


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

    def test_signal_formats_and_their_link(self):
        fits = {kind: [form.fits(s, kind) for s in (self.rgb, self.sub, self.full, self.half)]
                for kind in range(len(form.KINDS))}
        self.assertEqual(fits, {form.HDMI: [True] * 4, form.HDR10: [False, True, False, True],
                                form.HLG: [False, True, False, True], form.DVI: [True, False, False, False]})
        choices = signals.SOURCES[0].values()
        self.assertEqual(form.fitting(choices, self.rgb, form.HDR10), self.half)
        self.assertEqual(form.fitting(choices, self.half, form.DVI), self.rgb)
        self.assertIn("RGB · 8-bit DVI", self.rgb.link_report(self.caps, form.DVI))
        with self.assertRaises(ValueError):
            cables.Cables(formats=(0, 0, 0, 0, form.HDR10))
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        plugs = cables.Cables(formats=(form.HDR10, 0, 0, 0, form.DVI)).copy()
        plugs.publish(video)
        self.assertEqual(os.pread(video, 5, form.AT), bytes(plugs.formats))
        os.pwrite(video, (0x18010).to_bytes(4, "little"), form.READ_AT)
        self.assertTrue(form.hdr_read(video, 0x18010) and not form.hdr_read(video, 0x28010))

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

    def test_report_is_read_again_while_the_model_writes_it(self):
        key, mode, read = (1 << 16) | signals.DEFAULT, 7, os.pread
        with media.trial_disk("test", 1 << 16) as fd:
            os.pwrite(fd, cables.DDC_REPORT.pack(5, 2, 600, *([0] * 12), 5), 0)
            os.pwrite(fd, cables.AUDIO_REPORT.pack(5, key, mode, 6144, 148500, 0, 0, bytes(14), 5),
                      cables.AUDIO_REPORT_OFFSET)
            os.pwrite(fd, cables.EDGE_REPORT.pack(5, key, 61, 10**9, 61, 61, 61, 5), cables.RX_EDGES)
            for layout, sample in ((cables.DDC_REPORT, lambda: cables.capabilities(fd, 0)),
                                   (cables.AUDIO_REPORT, lambda: cables.audio_read(fd, key, mode)),
                                   (cables.EDGE_REPORT, lambda: cables.cadence(fd, key))):
                for busy in (0, cables.READ_ATTEMPTS - 1, cables.READ_ATTEMPTS):
                    updates = iter(range(busy))

                    def pread(file, size, offset):
                        data = read(file, size, offset)
                        # The first tag of an update is there, the last one is not.
                        return b"\6" + data[1:] if size == layout.size and next(updates, None) is not None else data

                    with self.subTest(size=layout.size, busy=busy), patch.object(cables.os, "pread", pread):
                        self.assertEqual(sample() is not None, busy < cables.READ_ATTEMPTS)


class Checks(unittest.TestCase):
    def test_controller_enable_and_edid_are_independent_before_lock(self):
        bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        devices = list(cables.EMPTY)
        devices[0] = devices[4] = signals.DEFAULT
        devices[2] = 1
        plugs = cables.Cables(devices)
        plugs.publish(video)
        # Channel 2 is HDMI 1. DDC is enabled on all four ports, but
        # only three have accepted EDID data. HDMI 5 uses the converter.
        os.pwrite(bus, bytes([4]), cables.SENSE)
        os.pwrite(bus, bytes([2]), cables.SELECT)
        os.pwrite(video, (0xbff).to_bytes(4, "little"), cables.DDC_LINES)
        os.pwrite(video, (1).to_bytes(4, "little"), cables.CABLES + 12)

        def sample():
            wire = plugs.status(video, bus, True)
            return board_monitor.describe("capture", {"sockets": {"cables": wire}}, ())

        lines = sample()
        self.assertEqual(lines[:7], ["HDMI 1 · Receiver", "Waiting for HDMI lock",
                                    "Input switch  HDMI 1", "5 V sense     High",
                                    "Hot plug      High", "DDC           Enabled", "EDID          Unavailable"])
        self.assertIn("5 V test plug · no clock", lines)
        self.assertEqual(lines[-3:], ["HDMI 5 · Converter", "Waiting for HDMI lock", "EDID          Unavailable"])
        # Pin evidence remains valid even without a capability snapshot.
        os.pwrite(video, (0xfff).to_bytes(4, "little"), cables.DDC_LINES)
        self.assertEqual(sample()[6], "EDID          Valid")
        os.pwrite(video, cables.RECEIVERS.pack(0, 0, (1 << 16) | signals.DEFAULT, 0),
                  cables.SOURCES + cables.GENERATORS.size)
        lines = sample()
        self.assertEqual(lines[:2], ["HDMI 1 · Receiver", "Clock locked · awaiting read"])
        self.assertEqual(lines.count("HDMI 1 · Receiver"), 1)

    def test_edid_failure_identifies_only_the_rejected_channel(self):
        bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))
        video = self.enterContext(media.trial_disk("sx7video", 1 << 20))
        link = self.enterContext(media.trial_disk("controller", 1 << 20))
        devices = list(cables.EMPTY)
        devices[0] = devices[4] = signals.DEFAULT
        plugs = cables.Cables(devices)
        plugs.publish(video)
        offset = cables.CONTROLLER_DDC + 2 * cables.DDC_REPORT.size

        def report(reason, end=7):
            flags = (reason << 16) | 1
            os.pwrite(link, cables.DDC_REPORT.pack(7, flags, *([0] * 13), end), offset)

        def sample():
            return plugs.status(video, bus, True, link)

        report(3)
        self.assertNotIn("edid_errors", sample())  # disabled bank
        os.pwrite(video, (0xbff).to_bytes(4, "little"), cables.DDC_LINES)
        for code, check in enumerate(("Base header", "Extension layout", "Base checksum",
                                      "CTA checksum", "CTA block length"), 1):
            report(code)
            wire = sample()
            self.assertEqual(wire["edid_errors"], [check, None, None, None, None])
            self.assertIsNone(wire["profiles"][0])
            self.assertNotIn("active", wire)
        report(4, 6)  # changing
        self.assertNotIn("edid_errors", sample())
        report(0)  # previous engine
        self.assertNotIn("edid_errors", sample())
        report(5)
        os.pwrite(video, (0x40001).to_bytes(4, "little"), cables.CABLES + 12)
        lines = board_monitor.describe("capture", {"sockets": {"cables": sample()}}, ())
        self.assertEqual([s for s in lines if s.startswith("Failed check")],
                         ["Failed check  CTA block length", "Failed check  CTA checksum"])
        os.pwrite(video, (0xfff).to_bytes(4, "little"), cables.DDC_LINES)
        os.pwrite(video, (3).to_bytes(4, "little"), cables.CABLES + 12)
        self.assertNotIn("edid_errors", sample())  # valid lines override stale reports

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
