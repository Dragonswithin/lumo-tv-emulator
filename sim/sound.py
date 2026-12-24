# SPDX-License-Identifier: GPL-2.0-or-later
"""Play the TV's speaker output on the computer, once the user asks for it.

The AV core copies every sample that its speaker output plays into the
sx7video page (hardware/lumo-sound.h), late by the TV's delay line, together
with the volume that the stock software sets in the TV's audio processor.
Samples reads both. sim/sound_path.py reads the rest of that page. Player
owns the host's audio device and follows the guest's sample rate and volume,
the board's clock divisor and the amplifier's gain and mute. Switch ties a
Player to the checkable action in the Session menu of sim/desktop.py, which
polls it on the window timer and stops it with the board. sim/optical.py
uses Samples and Switch to record the optical output.

A slowed board plays slower and lower by the same factor. Sound is
independent of the picture and is dropped, never queued, when either side
falls behind. Needs Qt Multimedia. Nothing opens a device before a click.
"""

from array import array
import os
import struct
import sys

from . import pcm


class Samples:
    """Reader of 16-bit stereo frames in the order that the guest played them."""

    HEADER = struct.Struct("<2I")  # rate in Hz, frames written modulo 2**32
    GAINS = struct.Struct("<2h")  # left and right in quarter decibels, after the header
    AHEAD = struct.Struct("<I")  # frames that a delay line keeps in the ring after the newest one
    SILENT = -512  # -128 dB, the lowest setting
    PAGE, RING, FRAMES = 0x40000, 0x41000, 32768
    WIDTH = 4

    def __init__(self, video, page=PAGE, ring=RING, most=FRAMES // 4, ahead=12):
        """ahead is the offset of the delay in the page."""
        self.video, self.page, self.ring, self.most = video, page, ring, most
        self.ahead = page + ahead
        self.count = self.header()[1]
        self.lost = 0  # frames that no call returned

    def header(self):
        return self.HEADER.unpack(os.pread(self.video, self.HEADER.size, self.page))

    def gains(self):
        """Return the factor that the TV's volume applies to each channel."""
        steps = self.GAINS.unpack(os.pread(self.video, self.GAINS.size, self.page + self.HEADER.size))
        return tuple(10 ** (n / 80) if n > self.SILENT else 0 for n in steps)

    def read(self):
        """Return the rate and the frames played since the last call.

        After a long gap, skip to the newest frames that one call may
        return. Return none if the writer reached them during the copy.
        """
        rate, count = self.header()
        passed = (count - self.count) % 2**32
        room = self.FRAMES - self.AHEAD.unpack(os.pread(self.video, self.AHEAD.size, self.ahead))[0]
        fresh = min(passed, self.most, room)
        self.count = count
        first = (count - fresh) % self.FRAMES
        part = min(fresh, self.FRAMES - first)
        data = (os.pread(self.video, part * self.WIDTH, self.ring + first * self.WIDTH)
                + os.pread(self.video, (fresh - part) * self.WIDTH, self.ring))
        if (self.header()[1] - count) % 2**32 > room - fresh:
            fresh, data = 0, b""
        self.lost += passed - fresh
        return rate, data


def shape(data, gains, repeat):
    """Apply the two channel gains and repeat each frame for a faster device."""
    if gains != (1, 1):
        values = array("h", data)
        if sys.byteorder == "big":
            values.byteswap()
        for side, gain in enumerate(gains):
            values[side::2] = array("h", (max(-32768, min(32767, round(v * gain))) for v in values[side::2]))
        if sys.byteorder == "big":
            values.byteswap()
        data = values.tobytes()
    if repeat > 1:
        frames = array("I", data)
        out = array("I", bytes(len(data) * repeat))
        for i in range(repeat):
            out[i::repeat] = frames
        data = out.tobytes()
    return data


class Player:
    """One host output. Raises RuntimeError when no device can play."""

    LATENCY = .2  # seconds of device buffer

    def __init__(self, video):
        from PySide6 import QtMultimedia

        self.qt = QtMultimedia
        self.device = QtMultimedia.QMediaDevices.defaultAudioOutput()
        if self.device.isNull():
            raise RuntimeError("No audio output found. Check your desktop sound settings.")
        self.samples = Samples(video)
        self.sink = self.stream = self.format = None
        self.repeat = 1

    def open(self, rate, divisor):
        self.close()
        self.format = rate, divisor
        fmt = self.qt.QAudioFormat()
        fmt.setChannelCount(2)
        fmt.setSampleFormat(self.qt.QAudioFormat.SampleFormat.Int16)
        for self.repeat, host in ((1, rate // divisor), (divisor, rate)):
            fmt.setSampleRate(host)
            if self.device.isFormatSupported(fmt):
                break
        else:
            raise RuntimeError(f"This output does not support {rate / 1000:g} kHz stereo.")
        self.sink = self.qt.QAudioSink(self.device, fmt)
        self.sink.setBufferSize(int(host * self.LATENCY) * Samples.WIDTH)
        self.stream = self.sink.start()
        if self.stream is None:
            raise RuntimeError("Could not start the audio output. Check your desktop sound settings.")

    def poll(self, amplifier, divisor):
        rate, data = self.samples.read()
        levels = pcm.levels(amplifier)
        if not data or not rate or not levels:
            return
        if self.format != (rate, divisor):
            self.open(rate, divisor)
        balance, volume = levels
        self.sink.setVolume(min(1, 4 * volume))  # pcm.levels leaves headroom for the test tone
        room = self.sink.bytesFree() // (Samples.WIDTH * self.repeat) * Samples.WIDTH
        gains = tuple(a * b for a, b in zip(balance, self.samples.gains(), strict=True))
        self.stream.write(shape(data[-room:] if room else b"", gains, self.repeat))

    def close(self):
        if self.sink:
            self.sink.reset()
            self.sink.deleteLater()
        self.sink = self.stream = self.format = None


class Switch:
    """The user's on/off action. An error turns it off and is reported once."""

    TIP = "Play the TV's speaker output on this computer."

    def __init__(self, action, report):
        self.action, self.report = action, report
        self.player = None
        action.setCheckable(True)
        action.setToolTip(self.TIP)

    def poll(self, board, data):
        if not self.action.isChecked():
            self.stop()
            return
        try:
            self.run(board, data)
        except ImportError:
            self.fail("Install Qt Multimedia for PySide6 to hear the TV.")
        except RuntimeError as exc:
            self.fail(str(exc))

    def run(self, board, data):
        self.player = self.player or Player(board.video)
        self.player.poll(data["sockets"]["amplifier"], board.clock_divisor)

    def fail(self, message):
        self.stop()
        self.action.setChecked(False)
        self.report(message)

    def stop(self):
        if self.player:
            self.player.close()
            self.player = None
