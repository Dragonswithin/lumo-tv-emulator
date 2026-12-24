# SPDX-License-Identifier: GPL-2.0-or-later
"""The HDMI sources that ask for copy protection, from the host's side.

hardware/lumo-hdcp.h plays such a source at HDMI 1 to 4: it asks the TV and
reports whether the TV answered. This module writes the selection to the
sx7video file and reads that report. sim/desktop.py keeps the panel black
while a source waits, as a player's picture would be. No key is involved
and no picture is encrypted.
"""
import os
import struct

KINDS = ("None", "HDCP 1.4", "HDCP 2.2")
OPEN = (0, 0, 0, 0)  # no port asks
PORTS = len(OPEN)
AT = 0x61b0  # SX7A_HDCP in hardware/lumo-connectors.h: the selection, then a report for each port
REPORT = struct.Struct("<4I")
OFF, ASKED, ANSWERED, FAILED = range(4)
STATES = ("off", "asked", "answered", "failed")


def check(kinds):
    if (not isinstance(kinds, tuple) or len(kinds) != PORTS
            or not all(type(kind) is int and 0 <= kind < len(KINDS) for kind in kinds)):
        raise ValueError("Expected a copy protection for HDMI 1 to 4")


def select(video, kinds):
    if os.pwrite(video, bytes(kinds), AT) != PORTS:
        raise ValueError("Incomplete copy protection selection")


def read(video):
    """(state, number of requests) for HDMI 1 to 4. Only the selected input can be more than off."""
    words = REPORT.unpack(os.pread(video, REPORT.size, AT + PORTS))
    return tuple((word & 3, word >> 8) for word in words)


def waiting(video, port, kind):
    """Whether the source at this port, counted from 0, still sends no picture."""
    return bool(kind) and read(video)[port][0] != ANSWERED


def line(kind, state, asked):
    """One row for the board monitor."""
    if not kind:
        return "HDCP          Not asked for"
    text = {OFF: "waiting for a lock", ASKED: "asked", FAILED: f"no answer, asked {asked:,} times",
            ANSWERED: "answered" if kind == 1 else "first message read, the rest is not modeled"}[state]
    return f"{KINDS[kind]:<14}{text[:1].upper()}{text[1:]}"
