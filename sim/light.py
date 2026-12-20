# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional JSA1130 light input."""
import os
import struct


LIGHT_INPUT = 0x6500  # lumo-light.h, host only
LIGHT_PRESENT = 1 << 31
LIGHT_MAX = 4095
LIGHT_REPORT = struct.Struct("<8I")
LIGHT_DETACHED = LIGHT_INPUT + 28


def check_light(level):
    if level is not None and (type(level) is not int or not 0 <= level <= LIGHT_MAX):
        raise ValueError("Expected a raw ambient light level from 0 to 4095 or no sensor")


def light_command(level):
    check_light(level)
    if level is None:
        raise ValueError("Choose whether to attach the light sensor before startup")
    return b"als" + level.to_bytes(2, "little")


def is_light(message):
    return (isinstance(message, bytes) and len(message) == 5 and message.startswith(b"als")
            and int.from_bytes(message[3:], "little") <= LIGHT_MAX)


def set_light(video, level):
    check_light(level)
    word = 0 if level is None else LIGHT_PRESENT | level
    # Only the bench permits unplug during a session. Keep a disconnect
    # pending until its next tick, even when reattached at the same level.
    if level is None and int.from_bytes(os.pread(video, 4, LIGHT_INPUT), "little") & LIGHT_PRESENT:
        if os.pwrite(video, struct.pack("<I", 1), LIGHT_DETACHED) != 4:
            raise ValueError("Could not disconnect the virtual sensor")
    if os.pwrite(video, struct.pack("<I", word), LIGHT_INPUT) != 4:
        raise ValueError("Could not set the virtual light level")


def light_status(video):
    data = os.pread(video, LIGHT_REPORT.size, LIGHT_INPUT)
    if len(data) != LIGHT_REPORT.size:
        raise ValueError("Short light sensor report")
    word, writes, inits, reads, samples, rejected, last, detached = LIGHT_REPORT.unpack(data)
    if word & ~LIGHT_MAX != LIGHT_PRESENT:
        return None
    if detached:
        writes = inits = reads = samples = rejected = last = 0
    measured = last & LIGHT_MAX if last & ~LIGHT_MAX == LIGHT_PRESENT else None
    return dict(level=word & LIGHT_MAX, writes=writes, inits=inits, reads=reads,
                samples=samples, rejected=rejected, measured=measured)
