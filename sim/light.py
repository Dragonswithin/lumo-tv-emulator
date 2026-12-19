# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional JSA1130 light input."""
import os
import struct


LIGHT_INPUT = 0x6500  # lumo-light.h, host only
LIGHT_PRESENT = 1 << 31
LIGHT_MAX = 4095
LIGHT_REPORT = struct.Struct("<7I")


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
    if os.pwrite(video, struct.pack("<I", word), LIGHT_INPUT) != 4:
        raise ValueError("Could not set the virtual light level")


def light_status(video):
    data = os.pread(video, LIGHT_REPORT.size, LIGHT_INPUT)
    if len(data) != LIGHT_REPORT.size:
        raise ValueError("Short light sensor report")
    word, writes, inits, reads, samples, rejected, last = LIGHT_REPORT.unpack(data)
    if word & ~LIGHT_MAX != LIGHT_PRESENT:
        return None
    measured = last & LIGHT_MAX if last & ~LIGHT_MAX == LIGHT_PRESENT else None
    return dict(level=word & LIGHT_MAX, writes=writes, inits=inits, reads=reads,
                samples=samples, rejected=rejected, measured=measured)
