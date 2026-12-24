# SPDX-License-Identifier: GPL-2.0-or-later
"""How each HDMI test source sends its picture: plain HDMI, HDR10, HLG or DVI, from the host's side.

hardware/lumo-format.h plays the source. This module writes the selection to
the sx7video file, says which signals a format has room for, and reads whether
the TV's firmware has read the HDR InfoFrame. HDMI 5 leads to the panel
converter, whose program does not know that InfoFrame, so HDR10 and HLG are
offered at HDMI 1 to 4 only. The chart keeps its normal levels in every format.
"""
import os
import struct

HDMI, HDR10, DVI, HLG = range(4)
KINDS = ("HDMI", "HDR10", "DVI", "HLG")
HDR = (HDR10, HLG)
PLAIN = (HDMI,) * 5
AT = 0x61c4  # SX7A_FORMAT in hardware/lumo-connectors.h: a byte for each socket
READ_AT = 0x61cc  # SX7A_FORMAT_READ
LIMIT = 600_000_000  # Hz, SX7A_LINK_LIMIT


def offered(port):
    """The formats of a socket, counted from 0."""
    return (HDMI, DVI) if port == 4 else (HDMI, HDR10, HLG, DVI)


def check(kinds):
    if (not isinstance(kinds, tuple) or len(kinds) != len(PLAIN)
            or not all(type(kind) is int and kind in offered(port) for port, kind in enumerate(kinds))):
        raise ValueError("Expected a signal format for HDMI 1 to 5")


def select(video, kinds):
    if os.pwrite(video, bytes(kinds), AT) != len(PLAIN):
        raise ValueError("Incomplete signal format selection")


def clock(signal, kind):
    """The link clock of an sx7a_signals.Signal in this format."""
    return signal.character_rate(10 if kind in HDR else 8)


def fits(signal, kind):
    """DVI has only RGB. HDR needs a faster link except with 4:2:2."""
    return clock(signal, kind) <= LIMIT and (kind != DVI or signal.color == 0)


def fitting(choices, signal, kind):
    """This signal, or the same timing with a color encoding that the format has room for."""
    if fits(signal, kind):
        return signal
    same = [s for s in choices if s.word & 511 == signal.word & 511 and fits(s, kind)]
    return max(same, key=lambda s: s.color, default=signal)


def hdr_read(video, key):
    """Whether the firmware has read the whole HDR InfoFrame of this lock."""
    return bool(key) and int.from_bytes(os.pread(video, 4, READ_AT), "little") == key
