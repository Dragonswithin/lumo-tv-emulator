# SPDX-License-Identifier: GPL-2.0-or-later
"""Check what sim/optical.py says about the optical socket and what it records.

`Core` writes made-up reports and frames where hardware/lumo-spdif.h puts
them. It takes the offsets and the order of the words from that header, so a
change on one side alone fails here. No guest and no audio device is used.
"""

import os
from pathlib import Path
import re
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import wave

from sim import optical, sound, sx7a_cables as cables, sx7a_cec as cec

HEADER = (Path(__file__).resolve().parents[1] / "hardware/lumo-spdif.h").read_text()
WORDS = re.findall(r"^    SPD_([A-Z_]+),", HEADER, re.M)
PAGE, RING = (int(re.search(rf"#define SPD_{name} +(0x[0-9a-f]+)u", HEADER)[1], 16) for name in ("PAGE", "RING"))

# Channel status as the stock firmware composes it: data, copies allowed, US broadcast, 48 kHz.
AC3 = dict(RATE=48000, STATE=0x16, PATH=0xaeaf8600, FORM=0x002600d8, STATUS=0x60260040, CORE=48002, BURSTS=1234,
           BURST=1 | 14336 << 16, PERIOD=1536)
PCM = dict(RATE=192000, STATE=0x13, PATH=0xaeaf8300, FORM=0x002600c0, PCM=48000, PEAKS=16384 | 8192 << 16)


class Core:
    """Sends frame n as the words (n, n + 1)."""

    def __init__(self, test):
        self.file = tempfile.TemporaryFile()
        test.addCleanup(self.file.close)
        self.fd = self.file.fileno()
        self.count = 0
        os.ftruncate(self.fd, 1 << 20)

    def report(self, **words):
        self.assert_known(words)
        os.pwrite(self.fd, struct.pack(f"<{len(WORDS)}I", *(
            self.count if name == "COUNT" else words.get(name, 0) for name in WORDS)), PAGE)
        return optical.read(self.fd)

    @staticmethod
    def assert_known(words):
        assert set(words) < set(WORDS), words

    def play(self, frames, rate=48000):
        for n in range(self.count, self.count + frames):
            os.pwrite(self.fd, self.frame(n), RING + n % sound.Samples.FRAMES * 4)
        self.count += frames
        return self.report(**{**AC3, "RATE": rate})

    @staticmethod
    def frame(n):
        return struct.pack("<2H", n & 0xffff, n + 1 & 0xffff)

    def expected(self, first, frames):
        return b"".join(self.frame(n) for n in range(first, first + frames))


class Words(unittest.TestCase):
    def setUp(self):
        self.core = Core(self)

    def shown(self, report, connected=True):
        return dict((line[:14].rstrip(), line[14:]) for line in optical.lines(report, connected))

    def test_bursts(self):
        report = self.core.report(**AC3)
        self.assertEqual(optical.signal(report), "AC-3 · 48 kHz")
        self.assertEqual(optical.summary(report), "Receiving: AC-3 · 48 kHz\n448 kbit/s")
        shown = self.shown(report)
        self.assertEqual({name: shown[name] for name in (
            "Receiver", "Signal", "Format", "Frame rate", "Burst", "Period", "Bit rate", "Status", "Copying",
            "Category", "Bursts", "Transmitter", "Source route", "Control", "Mute pin")}, {
            "Receiver": "Connected", "Signal": "AC-3 · 48 kHz", "Format": "AC-3", "Frame rate": "48,002 Hz",
            "Burst": "1,792 bytes", "Period": "1,536 frames", "Bit rate": "448 kbit/s", "Status": "Data · 48 kHz",
            "Copying": "Allowed", "Category": "Broadcast, US", "Bursts": "1,234", "Transmitter": "6",
            "Source route": "0xaeaf", "Control": "0x00d8", "Mute pin": "Off"})
        self.assertNotIn("Level", shown)
        for status, texts in ((0x40000050, ("Data · 96 kHz", "Restricted", "General")),
                              (0x20310080, ("PCM · no rate", "Allowed", "Broadcast, Europe"))):
            shown = self.shown(self.core.report(**{**AC3, "STATUS": status}))
            self.assertEqual((shown["Status"], shown["Copying"], shown["Category"]), texts)
        # E-AC-3 states its length in bytes and runs at four times the rate.
        for words, text in ((dict(RATE=192000, CORE=192000, BURST=21 | 1536 << 16, PERIOD=6144),
                             "E-AC-3 · 192 kHz\n384 kbit/s"),
                            (dict(BURST=11 | 8048 << 16, PERIOD=512), "DTS · 48 kHz\n754.5 kbit/s"),
                            (dict(BURST=0x5001 | 14336 << 16, PERIOD=0), "AC-3 · 48 kHz"),
                            (dict(BURST=4 | 8000 << 16, PERIOD=384), "Type 4 · 48 kHz\n1000 kbit/s"),
                            (dict(BURST=0, PERIOD=0), "Bitstream without bursts · 48 kHz")):
            self.assertEqual(optical.summary(self.core.report(**{**AC3, **words})), "Receiving: " + text)

    def test_pcm(self):
        report = self.core.report(**PCM, GAINS=0xffb0 | 24 << 16)
        self.assertEqual(optical.summary(report), "Receiving: PCM · 48 kHz\n-6.0 / -12.0 dBFS")
        shown = self.shown(report, connected=False)
        self.assertEqual((shown["Receiver"], shown["Signal"], shown["Level"], shown["PCM volume"]),
                         ("Disconnected", "PCM · 48 kHz", "-6.0 / -12.0 dBFS", "-20 / 6 dB"))
        self.assertIn("Stopped", optical.lines(report, False))
        for words, signal, level in ((dict(PEAKS=0), "PCM · 48 kHz", "Silent"), (dict(PCM=0), "PCM · silent", None),
                                     (dict(PCM=44101, PEAKS=32768), "PCM · 44.1 kHz", "0.0 / — dBFS")):
            report = self.core.report(**{**PCM, **words})
            self.assertEqual(optical.signal(report), signal)
            self.assertEqual(optical.summary(report), "\n".join(filter(None, ("Receiving: " + signal, level))))
        # The bitstream goes on beside PCM, with a channel status of its own.
        lines = optical.lines(self.core.report(**{**AC3, **PCM, "FORM": 0x80}), True)
        self.assertEqual([line[14:] for line in lines if line.startswith(("Copying", "Category", "Format"))],
                         ["Restricted", "General", "AC-3", "Allowed", "Broadcast, US"])

    def test_dark_socket(self):
        for words, reason in ((dict(PATH=0x300, STATE=0x30), "Muted by the TV"), (dict(PATH=0x300), "Transmitter off"),
                              (dict(), "No source selected"), (dict(PATH=0x600, STATE=0x16), "Bitstream stopped")):
            report = self.core.report(**{"STATE": 0x10, **words})
            self.assertEqual((optical.signal(report), optical.summary(report)), ("", f"No signal. {reason}."))
            self.assertIn(f"Signal        None · {reason}", optical.lines(report, True))
        for sender, text in ((7, "HDMI input · no compressed sound"), (5, "Unknown source 5")):
            self.assertEqual(optical.signal(self.core.report(STATE=0x10 | sender)), text)

    def test_compressed_sound_from_hdmi(self):
        for rate, burst, text in ((48000, 1 | 3072 << 16, "AC-3 from HDMI · 48 kHz\n96 kbit/s"),
                                  (192000, 21 | 384 << 16, "E-AC-3 from HDMI · 192 kHz\n96 kbit/s")):
            report = self.core.report(STATE=0x14, HDMI=rate, HDMI_BURST=burst)
            self.assertEqual(optical.summary(report), "Receiving: " + text)

    def test_nothing_before_the_av_core_runs(self):
        report = self.core.report(**{**AC3, "STATE": 0})
        self.assertIsNone(report)
        self.assertEqual((optical.signal(None), optical.summary(None)),
                         ("", "No signal. The TV's sound processors are not running."))
        self.assertEqual(optical.lines(None, True), ["Receiver      Connected", "Waiting for the AV core"])


class Files(unittest.TestCase):
    def setUp(self):
        self.core = Core(self)
        self.core.play(100)  # sent before the recording starts
        self.path = Path(self.enterContext(tempfile.TemporaryDirectory())) / "optical.wav"

    def recorded(self):
        with wave.open(str(self.path)) as file:
            self.assertEqual((file.getnchannels(), file.getsampwidth()), (2, 2))
            return file.getframerate(), file.readframes(file.getnframes())

    def test_frames_arrive_unchanged(self):
        recorder = optical.Recorder(self.core.fd, self.path)
        recorder.poll(self.core.report(**AC3))
        # The rate follows the clock's trim. The third read crosses the ring's end.
        for frames, rate in ((1, 44100), (20000, 44102), (20000, 44099)):
            recorder.poll(self.core.play(frames, rate))
        self.assertEqual(recorder.close(), "Optical output · 0.9 s recorded in optical.wav")
        self.assertEqual(self.recorded(), (44100, self.core.expected(100, 40001)))

    def test_lost_frames_are_counted(self):
        recorder = optical.Recorder(self.core.fd, self.path)
        recorder.poll(self.core.play(30000))
        self.assertEqual(recorder.close(), "Optical output · 0.5 s recorded in optical.wav · 5,424 frames lost")
        self.assertEqual(self.recorded()[1], self.core.expected(100 + 5424, 24576))

    def test_a_new_rate_or_a_full_file_ends_it(self):
        recorder = optical.Recorder(self.core.fd, self.path)
        recorder.poll(self.core.play(10))
        with self.assertRaisesRegex(RuntimeError, "changed to 192 kHz"):
            recorder.poll(self.core.play(10, 192000))
        with patch.object(optical.Recorder, "MOST_BYTES", 79), self.assertRaisesRegex(RuntimeError, "cannot be larger"):
            recorder.poll(self.core.play(10))
        recorder.close()
        self.assertEqual(self.recorded(), (48000, self.core.expected(100, 10)))

    def test_a_power_cycle_of_the_tv(self):
        recorder = optical.Recorder(self.core.fd, self.path)
        recorder.poll(self.core.play(10))
        self.core.count = 0
        os.pwrite(self.core.fd, bytes(1 << 20), 0)
        recorder.poll(optical.read(self.core.fd))
        recorder.poll(self.core.play(5))
        self.assertEqual(recorder.close(), "Optical output · 0.0 s recorded in optical.wav")
        self.assertEqual(self.recorded()[1], self.core.expected(100, 10) + self.core.expected(0, 5))


class Button:
    """The parts of a checkable QPushButton that Recording uses."""

    def __init__(self):
        self.checked, self.text, self.listeners = False, "", []
        self.toggled = SimpleNamespace(connect=self.listeners.append)

    def setCheckable(self, on):
        assert on

    def setToolTip(self, text):
        self.tip = text

    def setText(self, text):
        self.text = text

    def isChecked(self):
        return self.checked

    def setChecked(self, on):
        if on != self.checked:
            self.checked = on
            for listener in self.listeners:
                listener(on)


class Buttons(unittest.TestCase):
    def setUp(self):
        self.core = Core(self)
        self.core.play(5)
        self.path = Path(self.enterContext(tempfile.TemporaryDirectory())) / "optical.wav"
        self.messages, self.button = [], Button()
        self.board = SimpleNamespace(video=self.core.fd, clock_divisor=1)
        self.recording = optical.Recording(self.button, self.messages.append, lambda: str(self.path))

    def poll(self, connected=1):
        devices = [0] * len(cables.SOCKETS)
        devices[cables.OPTICAL] = connected
        sockets = dict(cables=dict(devices=devices))
        self.recording.poll(self.board, dict(sockets=sockets, optical=optical.read(self.core.fd)))

    def record(self, frames):
        self.button.setChecked(True)
        self.poll()
        self.core.play(frames)
        self.poll()

    def test_records_between_two_clicks(self):
        self.record(480)
        self.assertEqual((self.button.text, self.messages),
                         ("Stop recording", ["Optical output · recording to optical.wav"]))
        self.button.setChecked(False)
        self.poll()
        self.poll()
        self.assertEqual((self.button.text, self.messages[1:]),
                         ("Record…", ["Optical output · 0.0 s recorded in optical.wav"]))
        self.assertEqual(self.path.stat().st_size, 44 + 480 * 4)

    def test_unplugging_and_errors_stop_it_once(self):
        self.record(10)
        self.poll(connected=0)
        self.assertEqual((self.button.checked, len(self.messages)), (False, 2))
        self.record(10)
        self.core.play(10, 192000)
        self.poll()
        self.assertEqual(self.messages[3:], ["Optical output · 0.0 s recorded in optical.wav",
                                             "Recording ended. The sound changed to 192 kHz."])
        self.path = self.path.parent / "missing" / "optical.wav"
        self.record(10)
        self.poll()
        self.assertFalse(self.button.checked)
        self.assertEqual(self.messages[6:], ["Could not write the recording. No such file or directory"])

    def test_the_return_channel_feeds_a_sound_bar_at_hdmi_1(self):
        devices = [1] * len(cables.SOCKETS)

        def outlet(socket, kind=cec.SOUND_BAR, gate=optical.RETURN):
            wire = SimpleNamespace(devices=[SimpleNamespace(kind=kind)] * 5)
            report = self.core.report(**{**AC3, "STATE": 0x16 | gate})
            return optical.outlet(socket, dict(sockets=dict(cables=dict(devices=devices, cec=wire)), optical=report))

        self.assertEqual(outlet(0), "HDMI return channel")
        self.assertEqual([outlet(1), outlet(0, cec.PLAYER), outlet(0, gate=0)], [""] * 3)
        self.assertEqual(outlet(cables.OPTICAL, gate=0), "Optical output")

    def test_nothing_happens_without_a_file(self):
        def cancelled():
            self.poll()  # The window's timer runs on behind the dialog.
            return ""

        def unplugged():
            self.poll(connected=0)
            return str(self.path)

        for choose in (cancelled, unplugged):
            self.recording.choose = choose
            self.button.setChecked(True)
            self.poll()
            self.assertEqual((self.button.checked, self.button.text, self.messages), (False, "Record…", []))
            self.assertFalse(self.path.exists())
        self.recording.choose = lambda: str(self.path)
        self.button.setChecked(True)
        self.poll()
        self.recording.stop()
        self.assertEqual(self.messages[1:], ["Optical output · nothing recorded in optical.wav"])


if __name__ == "__main__":
    unittest.main()
