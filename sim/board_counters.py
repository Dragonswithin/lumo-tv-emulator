# SPDX-License-Identifier: GPL-2.0-or-later
"""Read the device models' counters for the panel, processors and I²C.

The engines publish these in the shared `lumo-sx7video` and controller
link files. Every function reads a copy and returns plain values. None
polls a guest driver or a live register, where a read could change the
device. sim/machine.py collects them into `Machine.observe()` and
sim/board_monitor.py turns them into text. A short file means that the
layout is wrong and raises ValueError. A report with an unknown version
or a torn sequence number reads as absent.
"""
from functools import lru_cache
import os
import struct
from typing import NamedTuple

from . import sx7b_display as planes
from .sx7_controller import PANEL


class ConverterActivity(NamedTuple):
    main_requests: int
    hdmi5_requests: int
    watchdog_queries: int
    placeholders: int
    timing_reads: int
    signal_reads: int


class ConverterOSD(NamedTuple):
    """Converter requests. The SX7 graphics planes have their own controls."""
    plane: bool | None
    on: int
    off: int
    on_ms: int
    off_ms: int
    source: int | None
    sources: int
    blanks: int


OSD_REPORT = struct.Struct("<I4s9I")
OSD_OFFSET = planes.FRCX_SCREEN + 4 + 28
PANEL_OFFSET = OSD_OFFSET + 44 + 44  # FRCX_PANEL, after the backlight record
LINE_OFFSET = PANEL_OFFSET + 4 + 4 * 83 + 4  # FRCX_LINE, after the picture record and FRCX_NAMED
FACTOR_OFFSET = LINE_OFFSET + 4  # FRCX_FACTOR


class PanelPower(NamedTuple):
    on: bool         # the guest has not switched the panel off for good
    lamps: int       # the picture rate that the guest named for the lamps, or 0
    held: bool       # the controller holds the converter in reset
    releases: int    # from reset, since the main board started


def panel_power(video):
    word, = struct.unpack("<I", os.pread(video, 4, PANEL_OFFSET))
    return PanelPower(not word & 1, word >> 8 & 255, bool(word & 2), word >> 16)


class ConverterLine(NamedTuple):
    lanes: int         # V-by-One lanes that the guest named, 0 for none
    unmeasured: bool   # their number changed, and the converter has not been told to measure them
    needed: int        # lanes for the main chip's picture, 0 without one
    flash_writes: int  # since the engines started. Each one wears a TV's converter

    @property
    def wrong(self):
        """The converter finds no signal if it shows the main chip."""
        return bool(self.lanes and self.needed and (self.unmeasured or self.lanes != self.needed))

    @property
    def fault(self):
        """What the TV software did wrong, if anything."""
        if not self.wrong:
            return ""
        if self.lanes != self.needed:
            return f"The TV software uses {self.lanes} lanes to the converter instead of {self.needed}"
        return f"The TV software has not let the converter measure its {self.lanes} lanes yet"


def converter_line(video):
    word, = struct.unpack("<I", os.pread(video, 4, LINE_OFFSET))
    return ConverterLine(word & 127, bool(word & 128), word >> 8 & 255, word >> 16)


def layer_factor(video):
    """What the converter multiplies the colors of its graphics layer with. 1 also stands for no request."""
    word, = struct.unpack("<I", os.pread(video, 4, FACTOR_OFFSET))
    return (word & 0xfff) / 0x800 if word >> 31 else 1


def converter_osd(video):
    raw = os.pread(video, OSD_REPORT.size, OSD_OFFSET)
    if len(raw) == OSD_REPORT.size:
        seq, layout, plane, on, off, on_ms, off_ms, source, sources, blanks, end = OSD_REPORT.unpack(raw)
        if (layout == b"OSD1" and seq == end == (on + off + sources + blanks) & 0xffffffff
                and plane <= 2 and source in (0, 1, 2, 13) and os.pread(video, 4, OSD_OFFSET) == raw[:4]):
            return ConverterOSD((None, False, True)[plane], on, off, on_ms, off_ms,
                                source - 1 if source else None, sources, blanks)
    return None


class PanelActivity(NamedTuple):
    primary: int
    overlay: int
    transfers: int
    spi_bytes: int
    ignored: int
    commands: int
    echoes: int
    malformed: int
    status_reads: int
    reply_bytes: int
    rejected: int
    untracked: int
    cover: int
    reads: int
    writes: int
    activity: ConverterActivity | None = None
    osd: ConverterOSD | None = None

    @property
    def cover_name(self):
        index = self.cover & 255
        if index < 2:
            return "Clear" if index else "No request"
        if index < len(planes.FRCX_PALETTE):
            return planes.FRCX_COLORS[planes.FRCX_PALETTE[index]].title()
        return "Other"


def panel_activity(video, link):
    # Read only host observations from lumo-flip.h, lumo-dimming.h,
    # frcx_report() and the C52 panel bus. Omit the converter command table.
    layers = os.pread(video, 20, 0)
    converter = os.pread(video, 32, planes.FRCX_COUNT)
    summary = os.pread(video, 28, planes.FRCX_SCREEN + 4)
    activity = None
    if len(summary) == 28 and summary[:4] == b"FRC1":
        activity = ConverterActivity(*struct.unpack_from("<6I", summary, 4))
    bus = os.pread(link, 8, PANEL)
    if len(layers) != 20 or len(converter) != 32 or len(bus) != 8:
        raise ValueError("Incomplete panel observations")
    first, second, *spi = struct.unpack("<5I", layers)
    return PanelActivity(first & 3, second & 3, *spi, *struct.unpack("<8I", converter),
                         *struct.unpack("=2I", bus), activity, converter_osd(video))


# lumo-media-stats.h. Each counter has one writer. Never read the live
# register file, where a read can claim a semaphore or consume a reply.
MEDIA = struct.Struct("<19I")
MEDIA_V1 = 0x3154414d


class MediaActivity(NamedTuple):
    raises: int
    timers: int
    timer_clears: int
    reads: int
    clears: int
    ports: tuple
    coalesced: int


def media_activity(video):
    raw = os.pread(video, 128 + MEDIA.size, 0x6600)
    if len(raw) != 128 + MEDIA.size:
        raise ValueError("Incomplete media processor counters")
    active = {}
    for name, offset in (("display", 0), ("av", 128)):
        version, *values = MEDIA.unpack_from(raw, offset)
        if version == MEDIA_V1:
            ports = tuple(tuple(values[i:i + 4]) for i in range(5, 17, 4)) if name == "av" else ()
            active[name] = MediaActivity(*values[:5], ports, values[17])
    return active


# avd-engine.c and avd-timing.h. These are model estimates for the
# board monitor. No field of the guest's picture table is sampled.
AVD_OFFSET = 0x8100
AVD_REPORT = struct.Struct("<I4s4I25Q")


class DecoderActivity(NamedTuple):
    av_clock: bool
    pending: int
    blocks_s: int
    bus_mb_s: int
    scan_bytes_s: int
    requests: int
    completed: int
    ready: int
    ends: int
    cancelled: int
    skipped: int
    filtered: int
    rejected: int
    rated: int
    over_period: int
    input_bytes: int
    reference_bytes: int
    output_bytes: int
    remaining_bytes: int
    core_ns: int
    bus_ns: int
    scan_ns: int
    wait_ns: int
    last_ns: int
    peak_ns: int
    late_ns: int
    graphics_ns: int
    shared_mb_s: int
    graphics_bytes_s: int


def decoder_activity(video):
    raw = os.pread(video, AVD_REPORT.size, AVD_OFFSET)
    if len(raw) != AVD_REPORT.size:
        raise ValueError("Incomplete decoder counters")
    seq, version, clock, pending, *values = AVD_REPORT.unpack(raw)
    if (version == b"AVT1" and not seq & 1 and clock <= 1 and pending <= 3
            and os.pread(video, 4, AVD_OFFSET) == raw[:4]):
        return DecoderActivity(bool(clock), pending, *values)
    return None


# lumo-arm-irqs.h. One count is one interrupt that a core accepted.
ARM_LINES = struct.Struct("<192I")


def arm_interrupts(video):
    """Accepted interrupts of the ARM cores as {line: count}, without idle lines."""
    raw = os.pread(video, ARM_LINES.size, 0x9000)
    if len(raw) != ARM_LINES.size:
        raise ValueError("Incomplete ARM interrupt counters")
    return {line: count for line, count in enumerate(ARM_LINES.unpack(raw)) if count}


def missing_starts(video):
    # lumo-i2c.h only counts START attempts without a modeled responder.
    page = os.pread(video, 4096, 0x7000)
    if len(page) != 4096:
        raise ValueError("Incomplete I²C counter page")
    return _targets(page)


@lru_cache(maxsize=1)
def _targets(page):
    # The M60-D1 driver numbers masters 1, 2, 3, 0 as Linux buses 0..3.
    return tuple((bus, address, writes, reads)
                 for bus, master in enumerate((1, 2, 3, 0))
                 for address, (writes, reads) in enumerate(
                     struct.iter_unpack("<II", page[master * 1024:(master + 1) * 1024]))
                 if writes or reads)
