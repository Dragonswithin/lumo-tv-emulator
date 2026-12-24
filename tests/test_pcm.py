# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the synthetic AV format, channel gates and finite host samples."""

from dataclasses import replace
import math
import os
import unittest
from unittest.mock import patch

from types import SimpleNamespace

from sim import board_monitor, media, pcm, sx7a_cables as cables


class Signals(unittest.TestCase):
    def test_precision_and_phase(self):
        for mode, (rate, bits) in enumerate(cables.PCM, 1):
            with self.subTest(rate=rate, bits=bits):
                loop = pcm.reference(2, mode)
                frames = list(pcm.FRAME.iter_unpack(loop.samples))
                self.assertEqual(len(frames), rate // 100)
                self.assertEqual(frames[0], (0, 0))
                for channel, hz in enumerate((400, 600)):
                    values = [f[channel] for f in frames]
                    step = 1 << (32 - bits)
                    self.assertTrue(all(v % step == 0 for v in values))
                    self.assertTrue(any(v % (2 * step) for v in values))
                    for i, sample in enumerate(values):
                        expected = math.sin(math.tau * hz * i / rate) * (0x7fffff << 8)
                        self.assertLessEqual(abs(expected - sample), step + 128)

    def test_av_replies_do_not_confirm_guest_audio(self):
        wire = dict(active=5, route="converter", audio_modes=[0, 0, 0, 0, 1])
        av = SimpleNamespace(ports=((1, 2, 3, 4), (5, 6, 7, 8)))
        data = dict(sockets=dict(cables=wire), media=dict(av=av))
        lines = board_monitor._capture(data)
        self.assertIn("AV replies   10 · all ports", lines)
        self.assertIn("Waiting for amplifier", lines)
        self.assertIn("Guest PCM output unverified", lines)
        wire["active"] = 1
        self.assertNotIn("Guest PCM output unverified", board_monitor._capture(data))

    def test_frame_publication(self):
        report = dict(port=1, mode=9, valid=True, clock_read=True, rate_read=True,
                      detector_read=True, packet_read=True)
        wire = dict(route="main", active=1, audio=report)
        self.assertIsNone(pcm.observe({}))
        for key in ("valid", "packet_read", "clock_read", "rate_read", "detector_read"):
            self.assertIsNone(pcm.observe(dict(wire, audio={**report, key: False})))
        self.assertIsNone(pcm.observe(dict(audio=dict(report, port=5))))
        for route, active in (("main", 2), ("main", None), (None, 1), ("converter", 1)):
            self.assertIsNone(pcm.observe(dict(wire, route=route, active=active)))
        expected = pcm.observe(wire)
        with media.trial_disk("test", pcm.BUFFER + len(expected.samples)) as ram:
            os.pwrite(ram, expected.samples, pcm.BUFFER)
            self.assertIsNone(pcm.observe(wire, ram))
            header = pcm.HEADER.pack(0x20f, 7, 480, 1 << 10)
            os.pwrite(ram, header, pcm.REPORT)
            self.assertEqual(pcm.observe(wire, ram), replace(expected, interrupts=7))
            self.assertIsNone(pcm.read_av(ram, 2, 9))
            self.assertIsNone(pcm.read_av(ram, 1, 8))
            for fields in ((0x20f, 0, 480, 1024), (0x20f, 7, 0xffffffff, 1024),
                           (0x20f, 7, 480, 0), (0x20f, 7, 480, 1028)):
                os.pwrite(ram, pcm.HEADER.pack(*fields), pcm.REPORT)
                self.assertIsNone(pcm.observe(wire, ram))
        with patch("sim.pcm.os.pread", side_effect=[header, expected.samples, bytes(4)]):
            self.assertIsNone(pcm.read_av(-1, 1, 9))
        for reread in (header[:4], pcm.HEADER.pack(0x20f, 8, 480, 1024),
                       pcm.HEADER.pack(0x20f, 7, 441, 1024), pcm.HEADER.pack(0x20f, 7, 480, 0)):
            with patch("sim.pcm.os.pread", side_effect=[header, expected.samples, expected.samples, reread]):
                self.assertIsNone(pcm.read_av(-1, 1, 9))

    def test_receiver_progress_before_picture(self):
        wire = dict(route="main", receiver=dict(port=1, sampled=True), audio_modes=[9, 0, 0, 0, 0])
        data = dict(sockets=dict(cables=wire))
        self.assertIn("Awaiting sound report", board_monitor._capture(data))
        report = dict(port=1, mode=9, rate=48000, depth=24, frames=5510, valid=True,
                      clock_read=False, rate_read=True, detector_read=True, packet_read=False)
        wire["audio"] = report
        lines = board_monitor._capture(data)
        self.assertIn("Awaiting InfoFrame, N/CTS", lines)
        self.assertIn("Input clock  5,510 frames", lines)
        self.assertNotIn("Audio data read", lines)
        self.assertNotIn("Waiting for amplifier", lines)
        report.update(clock_read=True, packet_read=True, valid=False)
        self.assertIn("Invalid sound report", board_monitor._capture(data))
        report["valid"] = True
        self.assertIn("Audio data read", board_monitor._capture(data))
        self.assertIsNone(pcm.observe(wire))

    def test_controls(self):
        amp = dict(master=48, channels=[48, 48], trim="complete", soft_mute=0, shutdown=False, blocked=0)
        self.assertEqual(pcm.levels(amp), ((1, 1), .25))
        self.assertAlmostEqual(pcm.levels(dict(amp, fine=3))[1], .25 * 10 ** (.375 / 20))
        self.assertIsNone(pcm.levels(None))
        for case in (dict(shutdown=True), dict(trim="busy"), dict(trim="idle"), dict(blocked=3),
                     dict(master=255), dict(master=207), dict(channels=[255, 255]), dict(soft_mute=3)):
            self.assertIsNone(pcm.levels({**amp, **case}))
        self.assertEqual(pcm.levels(dict(amp, soft_mute=1)), ((0, 1), .25))
        self.assertEqual(pcm.levels(dict(amp, channels=[48, 255])), ((1, 0), .25))
        self.assertEqual(pcm.levels(dict(amp, master=0, channels=[0, 0])), ((1, 1), 1))
        balance, volume = pcm.levels(dict(amp, master=50, channels=[48, 60]))
        self.assertAlmostEqual(balance[1], 10 ** (-6 / 20))
        self.assertAlmostEqual(volume, .25 * 10 ** (-1 / 20))

    def test_converter_status_and_main_receiver_are_independent(self):
        main = dict(port=1, mode=9, valid=True, clock_read=True, rate_read=True,
                    detector_read=True, packet_read=True)
        wire = dict(route="converter", active=5, audio=main)
        self.assertIsNone(pcm.observe(wire))
        status = dict(valid=True, status_read=True, khz=44)
        wire["converter_status"] = status
        for change in (dict(valid=False), dict(status_read=False), dict(khz=0), dict(khz=96)):
            self.assertIsNone(pcm.observe(dict(wire, converter_status=dict(status, **change))))
        self.assertIsNone(pcm.observe(dict(wire, active=None)))
        self.assertEqual(pcm.observe(dict(wire, route="main", active=1)), pcm.reference(1, 9))
        with media.trial_disk("test", pcm.BUFFER + 480 * pcm.FRAME.size) as ram:
            for khz, mode, tag in ((32, 1, 0x405), (44, 4, 0x409), (48, 7, 0x40d)):
                status["khz"] = khz
                loop = pcm.reference(5, mode)
                self.assertEqual(pcm.observe(wire), loop)
                self.assertIsNone(pcm.observe(wire, ram))
                os.pwrite(ram, loop.samples, pcm.BUFFER)
                os.pwrite(ram, pcm.HEADER.pack(tag, 5, loop.rate // 100, 1024), pcm.REPORT)
                self.assertEqual(pcm.observe(wire, ram), replace(loop, interrupts=5))
                self.assertIsNone(pcm.read_av(ram, 1, mode))
                self.assertIsNone(pcm.read_av(ram, 5, mode + 1))

    def test_playback(self):
        for mode in (1, 5, 9):
            loop = pcm.reference(1, mode)
            for rate in (32000, 44100, 48000):
                with self.subTest(mode=mode, rate=rate):
                    out = pcm.render(loop, (1, .5), rate)
                    self.assertEqual(len(out), 3 * rate * pcm.OUTPUT.size)
                    for i, gates in enumerate(((1, 0), (0, 1), (1, 1))):
                        part = out[4*i*rate:4*(i+1)*rate]
                        self.assertEqual(part[:4] + part[-4:], bytes(8))
                        # Check a full period inside the constant-gain part.
                        frames = list(pcm.OUTPUT.iter_unpack(part[rate:rate + 4*(rate//100)]))
                        for channel, gate in enumerate(gates):
                            peak = max(abs(f[channel]) for f in frames)
                            self.assertLessEqual(peak, pcm.PEAK)
                            self.assertAlmostEqual(peak, gate * pcm.PEAK / (channel + 1), delta=12 if gate else 0)
        with self.assertRaises(ValueError):
            pcm.render(replace(loop, samples=b""), (1, 1), 48000)
