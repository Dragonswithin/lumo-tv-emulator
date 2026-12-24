# SPDX-License-Identifier: GPL-2.0-or-later
"""What a receiver on the TV's optical socket or HDMI return channel gets, in words and as a recording.

The AV core's model publishes the frames that leave the socket and the state
of its two transmitters (hardware/lumo-spdif.h). read() takes one Report.
signal(), summary() and lines() word it for the event list, the Ports page
and the board monitor. Whether a receiver is connected is the caller's to
know, because the TV sends either way. The audio return channel carries the
same signal to a sound bar at HDMI 1. outlet() names the way by which the
device at a socket gets it.

Recorder writes the frames to a WAV file: PCM at the TV's optical volume, or
the bursts of compressed sound unchanged. FFmpeg can decode such a file, so
nothing is decoded here. Recording ties it to the button on the Ports page.
Neither opens a sound device.

Channel status and burst types follow IEC 60958-3 and IEC 61937-2. Where the
TV states the sampling frequency of PCM is not known, so the rate shown is
that of the AV core's output.
"""

from math import log10
import os
from pathlib import Path
import struct
from typing import NamedTuple
import wave

from . import sx7a_cables as cables, sx7a_cec as cec
from .sound import Samples, Switch

PAGE, RING = 0xf000, 0x10000
LAYOUT = struct.Struct("<2I2hI4H4I2HI2HI2HI")
DELAY = LAYOUT.size - 4  # offset of the last word
TRANSMITTER, PRESENT, MUTED, RETURN = 0xf, 0x10, 0x20, 0x40
RETURN_SOCKET = 0  # HDMI 1
PCM, BITSTREAM, HDMI = 3, 6, (4, 7, 11)

RATES = tuple(int(base * factor) for base in (32000, 44100, 48000) for factor in (.5, 1, 2, 4))
CODECS = {1: "AC-3", 11: "DTS", 12: "DTS", 21: "E-AC-3"}
PERIODS = {1: 1536, 21: 6144}  # frames from burst to burst, as HDMI brings them
IN_BYTES = (21,)  # Pd counts bits for the other types.
# Channel status has its first bit on top here, as in the TV's registers:
# bits 24 to 27 as Hz, and bits 8 to 15 without the last, the generation.
FREQUENCIES = {0: 44100, 1: 88200, 2: 22050, 3: 176400, 4: 48000, 5: 96000, 6: 24000, 7: 192000, 12: 32000}
CATEGORIES = {0x00: "General", 0x20: "Broadcast, Japan", 0x26: "Broadcast, US", 0x30: "Broadcast, Europe"}


class Report(NamedTuple):
    rate: int  # of the last frames that left the socket, in Hz
    frames: int
    left_gain: int  # quarter decibels
    right_gain: int
    state: int  # TRANSMITTER, 0 for a dark socket, and the flags above
    select: int  # registers of the audio processor
    route: int
    control: int
    category: int
    status: int  # the bitstream's channel status, bit 0 on top
    pcm_rate: int  # 0 while the AV core plays no PCM
    bitstream_rate: int  # 0 while its bitstream output stands still
    bursts: int
    kind: int  # Pc of the last burst, or 0
    length: int  # Pd
    period: int  # frames from burst to burst, or 0
    left_peak: int  # before the delay
    right_peak: int
    hdmi_rate: int  # of compressed sound from the HDMI input, or 0
    hdmi_kind: int  # Pc and Pd of its bursts
    hdmi_length: int
    delay: int  # frames of PCM that the TV's delay line holds back


def read(video):
    """The latest report, or None while the AV core is not running."""
    report = Report(*LAYOUT.unpack(os.pread(video, LAYOUT.size, PAGE)))
    return report if report.state & PRESENT else None


def outlet(socket, data):
    """How the device at this socket gets the signal, or "" if it does not."""
    ports = data["sockets"]["cables"]
    if not ports["devices"][socket]:
        return ""
    if socket == cables.OPTICAL:
        return "Optical output"
    report, wire = data.get("optical"), ports.get("cec")
    hears = socket == RETURN_SOCKET and report and report.state & RETURN and wire
    return "HDMI return channel" if hears and wire.devices[socket].kind == cec.SOUND_BAR else ""


def nominal(rate):
    """The standard rate that the TV's clock is trimmed around."""
    nearest = min(RATES, key=lambda standard: abs(standard - rate))
    return nearest if abs(nearest - rate) <= nearest / 100 else rate


def _khz(rate):
    return f"{rate / 1000:g} kHz"


def codec(kind):
    """Name of the compressed sound in bursts with this Pc, or "" for none."""
    return CODECS.get(kind & 31, f"Type {kind & 31}") if kind else ""


def burst_bytes(kind, length):
    return length if kind & 31 in IN_BYTES else length // 8


def _bit_rate(kind, length, period, rate):
    """Of the compressed sound, or "" before two bursts have come."""
    return f"{burst_bytes(kind, length) * 8 * rate / period / 1000:g} kbit/s" if kind and period else ""


def _own_bit_rate(report):
    return _bit_rate(report.kind, report.length, report.period, nominal(report.bitstream_rate))


def _hdmi_bit_rate(report):
    kind = report.hdmi_kind
    return _bit_rate(kind, report.hdmi_length, PERIODS.get(kind & 31), report.hdmi_rate)


def _bitstream(report):
    if not report.bitstream_rate:
        return ""
    return f"{codec(report.kind) or 'Bitstream without bursts'} · {_khz(nominal(report.bitstream_rate))}"


def signal(report):
    """The format that leaves the socket, or "" when it is dark."""
    sender = report.state & TRANSMITTER if report else 0
    if sender == PCM:
        return f"PCM · {_khz(nominal(report.pcm_rate))}" if report.pcm_rate else "PCM · silent"
    if sender == BITSTREAM:
        return _bitstream(report)
    if sender in HDMI:
        if not report.hdmi_kind:
            return "HDMI input · no compressed sound"
        return f"{codec(report.hdmi_kind)} from HDMI · {_khz(report.hdmi_rate)}"
    return f"Unknown source {sender}" if sender else ""


def _dark(report):
    if report.state & MUTED:
        return "Muted by the TV"
    if report.select >> 8 & 15 == PCM:
        return "Transmitter off"
    return "Bitstream stopped" if report.state & TRANSMITTER else "No source selected"


def _level(report):
    peaks = report.left_peak, report.right_peak
    if not any(peaks):
        return "Silent"
    return " / ".join(f"{20 * log10(peak / 32768):.1f}" if peak else "—" for peak in peaks) + " dBFS"


def summary(report):
    """What a connected receiver gets. The level or bit rate has a line of its own."""
    if report is None:
        return "No signal. The TV's sound processors are not running."
    text = signal(report)
    if not text:
        return f"No signal. {_dark(report)}."
    detail = ""
    if report.state & TRANSMITTER == BITSTREAM:
        detail = _own_bit_rate(report)
    elif report.state & TRANSMITTER in HDMI:
        detail = _hdmi_bit_rate(report)
    elif report.state & TRANSMITTER == PCM and report.pcm_rate:
        detail = _level(report)
    return "\n".join(filter(None, (f"Receiving: {text}", detail)))


def _origin(copying, category):
    code = category & 0xff
    return [f"Copying       {'Allowed' if copying else 'Restricted'}",
            f"Category      {CATEGORIES.get(code & 0xfe, f'{code:#04x}')}"]


def lines(report, connected):
    """The board monitor's view: the socket, the AV core's bitstream and the registers."""
    out = [f"Receiver      {'Connected' if connected else 'Disconnected'}"]
    if report is None:
        return [*out, "Waiting for the AV core"]
    sender = report.state & TRANSMITTER
    out.append(f"Signal        {signal(report) or f'None · {_dark(report)}'}")
    if sender == PCM:
        rate = report.rate or 48000
        out += [f"Level         {_level(report)}", f"Delay         {report.delay * 1000 / rate:.1f} ms",
                *_origin(report.control & 0x40, report.category)]
    if report.hdmi_kind:
        out.append(f"HDMI input    {codec(report.hdmi_kind)} · {_hdmi_bit_rate(report)}")
    out += ["", "AV core bitstream"]
    if not report.bitstream_rate:
        out.append("Stopped")
    else:
        out.append(f"Format        {codec(report.kind) or 'No bursts'}")
        out.append(f"Frame rate    {report.bitstream_rate:,} Hz")
        if report.kind:
            out.append(f"Burst         {burst_bytes(report.kind, report.length):,} bytes")
        if rate := _own_bit_rate(report):
            out += [f"Period        {report.period:,} frames", f"Bit rate      {rate}"]
        frequency = FREQUENCIES.get(report.status >> 4 & 15)
        out.append(f"Status        {'Data' if report.status & 1 << 30 else 'PCM'} · "
                   f"{_khz(frequency) if frequency else 'no rate'}")
        out += _origin(report.status & 1 << 29, report.status >> 16)
    out.append(f"Bursts        {report.bursts:,}")
    return [*out, "", "Audio processor",
            f"Transmitter   {report.select >> 8 & 15}",
            f"Source route  {report.route:#06x}",
            f"Control       {report.control:#06x}",
            f"PCM volume    {report.left_gain / 4:g} / {report.right_gain / 4:g} dB",
            f"Mute pin      {'On' if report.state & MUTED else 'Off'}",
            f"HDMI return   {'Open' if report.state & RETURN else 'Closed'}"]


class Recorder:
    """Write what leaves the socket to a WAV file, which this creates or replaces.

    The file has a single rate, so a new one ends the recording. Pauses in
    which the TV sends no frames are left out. The rate is the TV's own, so
    the file of a slowed board plays at normal speed.
    """

    MOST_BYTES = 2**32 - 2**16  # A WAV file counts its bytes in 32 bits.

    def __init__(self, video, path, source="Optical output"):
        self.source = source
        self.samples = Samples(video, PAGE, RING, Samples.FRAMES * 3 // 4, DELAY)
        self.name, self.rate, self.frames = Path(path).name, 0, 0
        self.file = wave.open(str(path), "wb")
        self.file.setparams((2, 2, 48000, 0, "NONE", ""))

    def poll(self, report):
        if report is None:  # A power cycle erased the page and its frame count.
            self.samples.count = 0
            return
        rate, data = self.samples.read()
        if not data:
            return
        rate, frames = nominal(rate), self.frames + len(data) // Samples.WIDTH
        if not self.rate:
            self.rate = rate
            self.file.setframerate(rate)
        if rate != self.rate:
            raise RuntimeError(f"Recording ended. The sound changed to {_khz(rate)}.")
        if frames * Samples.WIDTH > self.MOST_BYTES:
            raise RuntimeError("Recording ended. A WAV file cannot be larger.")
        self.file.writeframes(data)
        self.frames = frames

    def close(self):
        """Finish the file and say what is in it."""
        self.file.close()
        length = f"{self.frames / self.rate:.1f} s" if self.rate else "nothing"
        lost = f" · {self.samples.lost:,} frames lost" if self.samples.lost else ""
        return f"{self.source} · {length} recorded in {self.name}{lost}"


class Recording(Switch):
    """The button that records while the device at a socket gets the signal.

    socket() is asked once, when a recording starts. choose() asks for the file and may run its own event loop, in which the
    window goes on polling. Nothing is recorded before it returns a path.
    """

    TIP = "Save what the receiver gets as a WAV file. Compressed sound stays as it is."
    TEXTS = "Record…", "Stop recording"

    def __init__(self, button, report, choose, socket=lambda: cables.OPTICAL):
        super().__init__(button, report)
        self.choose, self.path, self.socket = choose, None, socket
        self.origin, self.source = cables.OPTICAL, "Optical output"
        button.setText(self.TEXTS[False])
        button.toggled.connect(self.toggled)

    def toggled(self, on):
        self.action.setText(self.TEXTS[on])
        self.path = None
        if on:
            self.origin = self.socket()
            path = self.choose()
            if path and self.action.isChecked():
                self.path = path
                self.report(f"{self.source} · recording to {Path(path).name}")
            else:
                self.action.setChecked(False)

    def poll(self, board, data):
        source = outlet(self.origin if self.action.isChecked() else self.socket(), data)
        self.source = source or self.source
        if not source:
            self.action.setChecked(False)
        super().poll(board, data)

    def run(self, board, data):
        if not self.path:
            return
        try:
            self.player = self.player or Recorder(board.video, self.path, self.source)
            self.player.poll(data["optical"])
        except OSError as exc:
            raise RuntimeError(f"Could not write the recording. {exc.strerror}") from exc

    def stop(self):
        recorder, self.player = self.player, None
        if recorder:
            try:
                self.report(recorder.close())
            except OSError as exc:
                self.report(f"Could not finish the recording. {exc.strerror}")
