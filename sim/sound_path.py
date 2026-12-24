# SPDX-License-Identifier: GPL-2.0-or-later
"""The TV's sound processing behind the AV core, in words for the board monitor.

The audio processor is a set of stages that the firmware connects by writing
the number of a source into the input register of each stage. read() takes the
registers that hardware/lumo-sound.h publishes. lines() follows both outputs
back to their source and lists the stages in the order of the sound, with
their settings.

Volume, trims, delay lines and the tone control (hardware/lumo-tone.h) are
applied to the sound that the computer gets. So are leveling and the surround
effects, as an approximation (hardware/lumo-srs.h). The parametric equalizers
are shown only: they correct the TV's own speakers, which the computer lacks,
and the unit of their quality is not known.

A mixer adds up to three sources. The list follows the one that leads to the
AV core's output 1, where a program's sound comes from, or else the first.

The firmware can also process the sound itself with DTS settings, before the
samples reach these stages. A stock guest did not (docs/HARDWARE.md).
"""

import os
import struct
from typing import NamedTuple

from .sound import Samples

HEAD = struct.Struct("<2I2hI5II")  # rate, count, gains, delay, control and four lengths, register count
MOST = 128  # registers, more than the model has
CLOCK = 48768  # samples of a delay line in one second
SPEAKERS, OPTICAL, MODE = 0x20, 0x0d, 0x34
BANDS = "100 Hz", "300 Hz", "1 kHz", "3 kHz", "10 kHz"  # as the TV's equalizer page names them
TONE, FIRST_EQ, SECOND_EQ = "Tone control", "Parametric EQ 1", "Parametric EQ 2"
LEVELING, EFFECTS = "Volume leveling", "Surround effects"
PROGRAM = "AV core output 1"


class Stage(NamedTuple):
    first: int  # number of its first output as a source
    outputs: int
    name: str
    register: int  # that names the source of its left channel
    shift: int = 8
    trim: int = 0  # its gain register
    line: int | None = None
    pairs: int = 1  # sources that it adds, in every second register


STAGES = (
    Stage(0x2e, 8, "Delay line 0", 0x36, line=0), Stage(0xae, 2, "Delay line 1", 0x4d, line=1),
    Stage(0xb0, 2, "Delay line 2", 0x4e, line=2), Stage(0xb2, 2, "Delay line 3", 0x4f, line=3),
    Stage(0x62, 2, "Speaker trim", 0x8052, 0, 0x52), Stage(0x69, 2, "Optical volume", 0x8059, 0, 0x59),
    Stage(0x72, 2, TONE, 0x8062, 0), Stage(0x98, 2, FIRST_EQ, 0x90), Stage(0x9a, 2, SECOND_EQ, 0x96),
    Stage(0x80, 6, "Surround decoder", 0x77), Stage(0x86, 6, "Surround", 0x7c), Stage(0x5a, 6, "Voice", 0x168),
    Stage(0xac, 2, LEVELING, 0x10f), Stage(0xa6, 6, EFFECTS, 0x10c),
    Stage(0x7a, 2, "Mixer 1", 0x8071, 0, pairs=3), Stage(0x7c, 2, "Mixer 2", 0x8100, 0, pairs=3),
)
SOURCES = ((0x3a, 8, PROGRAM), (0x42, 8, "AV core output 2"), (0x4a, 2, "AV core output 3"),
           (0x16, 8, "HDMI 1 to 4"), (0x36, 2, "S/PDIF receiver 1"), (0x38, 2, "HDMI 5"))
# Enable or overall gain, then the five bands of the left channel and the registers of their quality.
EQUALIZERS = {FIRST_EQ: (0x8090, range(0x91, 0x96), range(0x8091, 0x8096)),
              SECOND_EQ: (0x8096, range(0x97, 0x9c), range(0x8097, 0x809c))}


class State(NamedTuple):
    rate: int
    volume: tuple  # quarter decibels, master and trim together
    delay: int  # frames, as applied to the copy for the speakers
    control: int
    lengths: tuple  # samples
    registers: dict


def read(video):
    """The latest state, or None while the AV core is not running."""
    data = os.pread(video, HEAD.size + 4 * MOST, Samples.PAGE)
    rate, _, left, right, delay, control, *lengths, count = HEAD.unpack_from(data)
    if not 0 < count <= MOST:
        return None
    words = struct.unpack_from(f"<{count}I", data, HEAD.size)
    return State(rate, (left, right), delay, control, tuple(n & 0x1ffff for n in lengths),
                 {word >> 16: word & 0xffff for word in words})


def path(registers, route):
    """The name of what feeds this output and its stages, first to last."""
    return _origin(registers, registers.get(route, 0) >> 8, ())


def _origin(registers, source, later):
    if not source:
        return "Nothing connected", list(later)
    stage = next((s for s in STAGES if s.first <= source < s.first + s.outputs), None)
    if stage is None:
        name = next((name for first, size, name in SOURCES if first <= source < first + size), None)
        return name or f"Source {source:#04x}", list(later)
    if stage in later:
        return "Loop", list(later)
    sources = [registers.get(stage.register + 2 * k, 0) >> stage.shift & 0xff for k in range(stage.pairs)]
    ways = [_origin(registers, s, (stage, *later)) for s in sources if s] or [("Nothing connected", [stage, *later])]
    return next((way for way in ways if way[0] == PROGRAM), ways[0])


def _signed(byte):
    return (byte & 0xff ^ 0x80) - 0x80


def _gain(word):
    return ((word ^ 0x8000) - 0x8000 >> 6) / 4


def running(state, line):
    return bool(state.registers.get(MODE, 0) & 0x8000) and state.control >> 30 - 2 * line & 3 == 3


def _setting(state, stage):
    if stage.line is not None:
        return f"{state.lengths[stage.line] * 1000 / CLOCK:.1f} ms" if running(state, stage.line) else "Stopped"
    if stage.trim:
        return " / ".join(f"{_gain(state.registers.get(stage.trim + k, 0)):g}" for k in range(2)) + " dB"
    if stage.name == LEVELING:
        return "On, approximated" if state.registers.get(0xe107, 0) & 1 else "Off"
    if stage.name == EFFECTS:
        return "Off" if state.registers.get(0xe205, 0) & 0x8000 else "On, approximated"
    if stage.name in EQUALIZERS:
        _, bands, _ = EQUALIZERS[stage.name]
        words = [state.registers.get(r, 0) for r in bands]
        return "Not set up" if not any(words) else "Flat" if all(w >> 11 == 19 for w in words) else "Set"
    return ""


def _tone(registers):
    """The tone control's mode and its settings in eighths of a decibel."""
    def bands(*places):
        return " ".join(f"{_signed(registers.get(r, 0) >> shift) / 8:+g}" for r, shift in places)

    if not registers.get(0x8066, 0) & 1:
        return ["Mode          Bass and treble", f"Bass          {bands((0x63, 8))} dB",
                f"Treble        {bands((0x63, 0))} dB"]
    places = [(0x64, 8), (0x64, 0), (0x65, 8), (0x65, 0), (0x66, 8), (0x66, 0), (0x8064, 0)]
    count = 5 if registers.get(0x62, 0) & 0xff == 1 else 7
    return [f"Mode          Graphic, {count} bands",
            *(f"{name:<14}{bands(place)} dB" for name, place in zip(BANDS, places))]


def _equalizer(registers, name):
    overall, bands, quality = EQUALIZERS[name]
    out = ["", f"{name} · speaker correction, not applied", f"Overall gain  {registers.get(overall, 0) & 0xff} (unit unknown)"]
    for i, (band, q) in enumerate(zip(bands, quality, strict=True)):
        word = registers.get(band, 0)
        hertz = (word & 0x7ff) * (10 if i else 1)
        out.append(f"{hertz:>6,} Hz     {(word >> 11) - 19:+d} dB · quality {registers.get(q, 0) & 0xff}")
    return out


def lines(state):
    if state is None:
        return ["Waiting for the AV core"]
    out, seen = [], {}
    for title, route in (("Speakers", SPEAKERS), ("Optical PCM", OPTICAL)):
        source, stages = path(state.registers, route)
        out += [*([""] if out else []), title, f"  {source}"]
        for stage in stages:
            out.append(f"  {stage.name:<17} {_setting(state, stage)}".rstrip())
            seen[stage.name] = _setting(state, stage)
    out += ["", f"Speaker volume {_gain(state.registers.get(0x50, 0)):g} dB",
            f"Speaker delay  {state.delay * 1000 / state.rate if state.rate else 0:.1f} ms applied"]
    if TONE in seen:
        out += ["", TONE, *_tone(state.registers)]
    for name in EQUALIZERS:
        if seen.get(name) == "Set":
            out += _equalizer(state.registers, name)
    return out
