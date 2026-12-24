# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional, user-started stereo diagnostic for the bench and CPU demo."""

import time

from PySide6.QtCore import QBuffer, QIODevice
from PySide6.QtWidgets import QFrame

from . import pcm, sx7a_cables as cables
from .sx7a_widgets import button, label, layout, restyle


class Output:
    """Play one finite buffer. Never open a host output before a click."""

    def __init__(self, loop, balance, volume):
        from PySide6.QtMultimedia import QAudioFormat, QAudioSink, QMediaDevices

        device = QMediaDevices.defaultAudioOutput()
        if device.isNull():
            raise RuntimeError("No audio output found. Check your desktop sound settings.")
        fmt = QAudioFormat()
        fmt.setChannelCount(2)
        fmt.setSampleFormat(QAudioFormat.SampleFormat.Int16)
        for rate in dict.fromkeys((loop.rate, 48000, 44100)):
            fmt.setSampleRate(rate)
            if device.isFormatSupported(fmt):
                break
        else:
            raise RuntimeError("This output does not support 16-bit stereo.")
        self.sink = QAudioSink(device, fmt)
        self.buffer = QBuffer(self.sink)
        self.buffer.setData(pcm.render(loop, balance, rate))
        self.buffer.open(QIODevice.ReadOnly)
        self.sink.setVolume(volume)
        self.volume = volume
        self.started = time.monotonic()
        self.sink.start(self.buffer)

    def poll(self, volume):
        # Qt renamed the enum namespace from QAudio to QtAudio. Both
        # versions use the same state and error names.
        state = self.sink.state().name
        if state == "IdleState" and self.buffer.atEnd():
            return None
        if state == "StoppedState" or self.sink.error().name != "NoError":
            raise RuntimeError("Could not play the test. Check your desktop audio output.")
        if time.monotonic() - self.started > 5:
            raise RuntimeError("Audio output timed out.")
        if self.volume != volume:
            self.sink.setVolume(volume)
            self.volume = volume
        return min(2, self.sink.processedUSecs() // 1_000_000)

    def close(self):
        self.sink.reset()  # discard any queued samples immediately
        self.sink.deleteLater()


class StereoTest(QFrame):
    def __init__(self):
        super().__init__()
        box = layout(self, gap=7)
        self.play = button("Play stereo test", "loud")
        self.play.setToolTip("Three seconds on your computer’s default output. Left, right, then both.")
        self.play.clicked.connect(self.toggle)
        box.addWidget(self.play)
        self.note = label("", "muted")
        self.note.setWordWrap(True)
        box.addWidget(self.note)
        self.output = self.loop = self.levels = None
        self.error = ""
        self.hide()

    def finish(self):
        if self.output:
            self.output.close()
            self.output = None
            self.play.setText("Play stereo test")

    def stop(self):
        self.finish()
        self.loop = self.levels = None
        self.error = ""
        self.play.setEnabled(False)

    def toggle(self):
        if self.output:
            self.finish()
        elif self.loop and self.levels:
            self.error = ""
            try:
                self.output = Output(self.loop, *self.levels)
                self.play.setText("Stop stereo test")
            except ImportError:
                self.error = "Install Qt Multimedia for PySide6 to hear the test."
            except RuntimeError as exc:
                self.error = str(exc)

    def update_state(self, board, data, port):
        wire = data["sockets"]["cables"]
        loop = data.get("tone")
        levels = pcm.levels(data["sockets"]["amplifier"])
        if board.standby or board.screen_off:
            reason = "Turn on the TV to run the test."
        elif board.demo and data["graphics"]["flips"][0]:
            reason = "Restart the demo with Power to return to HDMI."
        elif cables.coded(board.cables.audio[port - 1]):
            reason = "The stereo test needs a PCM format."
        elif wire.get("active") != port:
            reason = f"Select HDMI {port} and wait for the picture."
        elif not loop or loop.port != port:
            reason = "Waiting for the audio format."
        elif not levels:
            reason = "Check the amplifier volume and mute."
        else:
            reason = ""
        if (reason or not self.loop or (loop.port, loop.mode) != (self.loop.port, self.loop.mode)
                or levels[0] != self.levels[0]):
            self.stop()
        if not reason:
            self.loop, self.levels = loop, levels
        self.play.setEnabled(not reason)
        message = reason or "3 seconds  ·  Left, right, then both"
        if not reason and port == 5:
            message = f"16-bit test at {loop.rate / 1000:g} kHz  ·  3 seconds"
        if self.output:
            try:
                phase = self.output.poll(levels[1])
                if phase is None:
                    self.finish()
                else:
                    message = ("Left  ·  400 Hz", "Right  ·  600 Hz", "Both channels")[phase]
            except RuntimeError as exc:
                self.finish()
                self.error = str(exc)
        self.note.setText(self.error or message)
        restyle(self.note, "warning", bool(self.error))
