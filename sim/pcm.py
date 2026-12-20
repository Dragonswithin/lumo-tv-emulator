# SPDX-License-Identifier: GPL-2.0-or-later
"""Stereo diagnostic for the bench and original AV program."""

from dataclasses import dataclass, field
from functools import lru_cache
from math import sin, tau
import os
import struct

from . import sx7a_cables as cables
from .amp import LOWEST_GAIN, gain

REPORT = 0x10200
HEADER = struct.Struct("<4I")  # channel and InfoFrame byte 2, IRQs, loop frames, Cause
BUFFER = 0x12000
FRAME = struct.Struct("<ii")  # stereo, signed and left-aligned
OUTPUT = struct.Struct("<hh")
PEAK = 4096  # even at full host gain the preview peaks at -18 dBFS
RECEIVER_READS = (("packet_read", "InfoFrame"), ("clock_read", "N/CTS"),
                  ("rate_read", "rate"), ("detector_read", "detector"))


def cycle(rate):
    """One 100 Hz sine cycle at 24-bit precision."""
    count = rate // 100
    return tuple(round(0x7fffff * sin(tau * i / count)) << 8 for i in range(count))


def table():
    """Sample ROM included in the AV program, in rate code order."""
    return b"".join(struct.pack("<i", value) for rate in (32000, 44100, 48000) for value in cycle(rate))


@dataclass(frozen=True)
class Loop:
    port: int  # physical HDMI number
    mode: int
    samples: bytes = field(repr=False)
    interrupts: int = 0

    @property
    def rate(self):
        return cables.PCM[self.mode - 1][0]


@lru_cache(maxsize=39)
def reference(port, mode):
    """The bench uses a local generator in place of the AV processor."""
    rate, depth = cables.PCM[mode - 1]
    wave = cycle(rate)
    mask = -1 << (32 - depth)
    samples = b"".join(FRAME.pack(wave[4 * i % len(wave)] & mask, wave[6 * i % len(wave)] & mask)
                       for i in range(len(wave)))
    return Loop(port, mode, samples)


def read_av(ram, port, mode):
    """Copy a published loop for exactly this receiver and format."""
    if not 1 <= port <= 5 or not 1 <= mode <= len(cables.PCM):
        return None
    rate, depth = divmod(mode - 1, 3)
    if port == 5 and depth:
        return None
    channel = 4 if port == 5 else cables.SWITCH[port - 1]
    expected = (channel << 8) | ((rate + 1) << 2) | (depth + 1)
    raw = os.pread(ram, HEADER.size, REPORT)
    if len(raw) != HEADER.size:
        return None
    tag, count, frames, cause = HEADER.unpack(raw)
    if (tag != expected or frames != cables.PCM[mode - 1][0] // 100 or not count
            or (cause >> 10) & 63 != 1 or cause & 0x7c):
        return None
    size = frames * FRAME.size
    samples = os.pread(ram, size, BUFFER)
    # A channel can return to the same format during a copy. Check the
    # message count and Cause too, after both reads of the sample buffer.
    if (len(samples) != size or samples != os.pread(ram, size, BUFFER)
            or os.pread(ram, HEADER.size, REPORT) != raw):
        return None
    return Loop(port, mode, samples, count)


def observe(wire, ram=None):
    """Choose the selected audio path even when both receivers hold a lock."""
    if wire.get("route") == "converter":
        status = wire.get("converter_status")
        if (wire.get("active") != 5 or not status or not status["valid"] or not status["status_read"]):
            return None
        # Only the rate reaches the guest, rounded down to whole kHz.
        # The generated loop is always 16-bit, independent of source depth.
        mode = {32: 1, 44: 4, 48: 7}.get(status["khz"])
        if not mode:
            return None
        return reference(5, mode) if ram is None else read_av(ram, 5, mode)
    audio = wire.get("audio")
    if not audio or not audio["valid"] or not all(audio[key] for key, _ in RECEIVER_READS):
        return None
    port, mode = audio["port"], audio["mode"]
    if (wire.get("route") != "main" or wire.get("active") != port
            or not 1 <= port <= 4 or not 1 <= mode <= len(cables.PCM)):
        return None
    return reference(port, mode) if ram is None else read_av(ram, port, mode)


def levels(amp):
    """Return relative L/R gains and a live volume, or None for silence.

    TAS5707 SLOS556B tables 11-12. The diagnostic adds 30 dB of
    headroom at unity and silences reserved control values.
    """
    if not amp or amp["shutdown"] or amp["trim"] != "complete" or amp["master"] > LOWEST_GAIN:
        return None
    mute = amp["blocked"] | amp["soft_mute"]
    left, right = (0 if mute & (1 << i) or value > LOWEST_GAIN else 10 ** (gain(value) / 20)
                   for i, value in enumerate(amp["channels"]))
    peak = max(left, right)
    if not peak:
        return None
    master = 10 ** (gain(amp["master"], amp.get("fine", 0)) / 20)
    return (left / peak, right / peak), min(1, master * peak / 4)


def render(loop, balance, rate):
    """Three one-second bursts. Resample the short loop for a fixed-rate sink."""
    frames = list(FRAME.iter_unpack(loop.samples))
    length = rate // 100
    if len(frames) != loop.rate // 100 or rate not in (32000, 44100, 48000):
        raise ValueError("Invalid stereo test format")
    # Interpolate across the seam as well. All three rates give an
    # integral number of frames per 10 ms and both channels end in phase.
    samples = []
    for i in range(length):
        index, remainder = divmod(i * len(frames), length)
        a, b = frames[index], frames[(index + 1) % len(frames)]
        samples.append(tuple((x + (y - x) * remainder / length) * gain * PEAK / (1 << 31)
                             for x, y, gain in zip(a, b, balance, strict=True)))

    def burst(left, right):
        def block(start, step):
            out = bytearray()
            for i, (l, r) in enumerate(samples):
                gain = start + i * step
                out.extend(OUTPUT.pack(round(l * left * gain), round(r * right * gain)))
            return bytes(out)

        step = 1 / (length - 1)
        return block(0, step) + block(1, 0) * 98 + block(1, -step)

    return burst(1, 0) + burst(0, 1) + burst(1, 1)
