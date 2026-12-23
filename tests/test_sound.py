# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the reader of the speaker samples and volume and the player's rate and level.

Writes made-up frames in the layout of hardware/lumo-sound.h. A stand-in
for Qt Multimedia records what would reach the device, so no audio device
is opened.
"""

from array import array
import os
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from sim import sound

AMP = dict(shutdown=False, trim="complete", master=0x30, fine=0, blocked=0, soft_mute=0, channels=(0x30, 0x30))


class Guest:
    """Plays frame n as the pair (n, -n)."""

    def __init__(self, count=0):
        self.file = tempfile.TemporaryFile()
        self.fd = self.file.fileno()
        os.ftruncate(self.fd, 1 << 20)
        self.count = count
        self.play(0)

    def play(self, frames, rate=48000):
        for n in range(self.count, self.count + frames):
            os.pwrite(self.fd, self.frame(n), 0x41000 + n % 32768 * 4)
        self.count = (self.count + frames) % 2**32
        os.pwrite(self.fd, struct.pack("<2I", rate, self.count), 0x40000)

    def volume(self, left, right):
        os.pwrite(self.fd, struct.pack("<2h", left, right), 0x40008)

    @staticmethod
    def frame(n):
        return struct.pack("<hh", n % 1000, -(n % 1000))

    def expected(self, first, frames):
        return b"".join(self.frame(n) for n in range(first, first + frames))


class Reader(unittest.TestCase):
    def test_returns_each_frame_once_and_in_order(self):
        guest = Guest(32700)
        self.addCleanup(guest.file.close)
        samples = sound.Samples(guest.fd)
        self.assertEqual(samples.read(), (48000, b""))
        for frames in (1, 100, 700):  # the second read crosses the end of the ring
            first = guest.count
            guest.play(frames, 44100)
            self.assertEqual(samples.read(), (44100, guest.expected(first, frames)))
        self.assertEqual(samples.read(), (44100, b""))

    def test_skips_to_the_newest_frames_after_a_gap(self):
        guest = Guest()
        self.addCleanup(guest.file.close)
        samples = sound.Samples(guest.fd)
        guest.play(20000)
        self.assertEqual(samples.read()[1], guest.expected(20000 - 8192, 8192))
        self.assertEqual(samples.lost, 20000 - 8192)

    def test_drops_frames_that_were_replaced_during_the_copy(self):
        guest = Guest()
        self.addCleanup(guest.file.close)
        samples = sound.Samples(guest.fd)
        for later, lost in ((32768 - 500, 0), (32768 - 499, 500)):
            guest.play(500)
            expected = guest.expected(guest.count - 500, 500)
            with patch.object(samples, "header", side_effect=((48000, guest.count), (48000, guest.count + later))):
                self.assertEqual(samples.read(), (48000, b"" if lost else expected))
            self.assertEqual(samples.lost, lost)

    def test_shape_scales_channels_and_repeats_frames(self):
        data = array("h", [1000, -1000, 300, 301]).tobytes()
        self.assertEqual(sound.shape(data, (1, 1), 1), data)
        self.assertEqual(array("h", sound.shape(data, (1, .5), 2)).tolist(),
                         [1000, -500, 1000, -500, 300, 150, 300, 150])
        self.assertEqual(array("h", sound.shape(data, (40, 40), 1)).tolist(), [32767, -32768, 12000, 12040])

    def test_volume_is_in_quarter_decibels(self):
        guest = Guest()
        self.addCleanup(guest.file.close)
        samples = sound.Samples(guest.fd)
        self.assertEqual(samples.gains(), (1, 1))
        for steps, gains in (((-80, 80), (.1, 10)), ((-24, -511), (.501, 0)), ((-512, -600), (0, 0))):
            guest.volume(*steps)
            for got, expected in zip(samples.gains(), gains, strict=True):
                self.assertAlmostEqual(got, expected, 3)
        self.assertEqual(samples.gains(), (0, 0))


class Output(unittest.TestCase):
    def setUp(self):
        self.guest = guest = Guest()
        self.addCleanup(guest.file.close)
        self.player = sound.Player.__new__(sound.Player)
        self.opened, self.written, self.volumes = [], [], []
        self.supported = {12000, 48000}
        self.free = 1 << 20

        class Format:
            SampleFormat = SimpleNamespace(Int16=2)
            setChannelCount = setSampleFormat = lambda *_: None

            def setSampleRate(self, rate):
                self.rate = rate

        def sink(_, fmt):
            self.opened.append(fmt.rate)
            return SimpleNamespace(setBufferSize=lambda size: None, setVolume=self.volumes.append,
                                   start=lambda: SimpleNamespace(write=self.written.append),
                                   bytesFree=lambda: self.free, reset=lambda: None, deleteLater=lambda: None)

        self.player.qt = SimpleNamespace(QAudioFormat=Format, QAudioSink=sink)
        self.player.device = SimpleNamespace(isFormatSupported=lambda fmt: fmt.rate in self.supported)
        self.player.samples = sound.Samples(guest.fd)
        self.player.sink = self.player.stream = self.player.format = None

    def test_follows_rate_and_clock_divisor(self):
        self.guest.play(480)
        self.player.poll(AMP, 4)
        self.assertEqual((self.opened, self.written), ([12000], [self.guest.expected(0, 480)]))
        self.supported = {48000}  # repeat frames when the device has no low rates
        self.guest.play(10)
        self.player.poll(AMP, 2)
        self.assertEqual(self.opened, [12000, 48000])
        self.assertEqual(len(self.written[1]), 10 * 4 * 2)
        self.guest.play(10, 44100)
        with self.assertRaisesRegex(RuntimeError, "44.1 kHz"):
            self.player.poll(AMP, 1)

    def test_volume_scales_the_samples(self):
        self.guest.volume(0, -80)
        self.guest.play(30)
        self.player.poll(AMP, 1)
        self.assertEqual(array("h", self.written[0])[-2:].tolist(), [29, -3])

    def test_mute_and_a_full_device_drop_sound(self):
        self.guest.play(10)
        self.player.poll({**AMP, "soft_mute": 3}, 1)
        self.player.poll(None, 1)
        self.assertEqual(self.opened, [])
        self.free = 5 * 4
        self.guest.play(10)
        self.player.poll(AMP, 1)
        self.assertEqual(self.written, [self.guest.expected(15, 5)])
        self.player.poll({**AMP, "master": 0x60}, 1)
        self.guest.play(1)
        self.player.poll({**AMP, "master": 0x60}, 1)
        self.assertLess(self.volumes[1], self.volumes[0])

    def test_switch_turns_off_after_an_error(self):
        messages, states = [], []
        action = SimpleNamespace(setCheckable=lambda on: None, setToolTip=lambda text: None,
                                 isChecked=lambda: not states, setChecked=states.append)
        switch = sound.Switch(action, messages.append)
        self.supported.clear()
        self.guest.play(10)
        switch.player = self.player
        board = SimpleNamespace(video=self.guest.fd, clock_divisor=1)
        switch.poll(board, dict(sockets=dict(amplifier=AMP)))
        self.assertEqual((messages, states, switch.player), (["This output does not support 48 kHz stereo."], [False], None))
        switch.poll(board, dict(sockets=dict(amplifier=AMP)))
        self.assertEqual(len(messages), 1)


if __name__ == "__main__":
    unittest.main()
