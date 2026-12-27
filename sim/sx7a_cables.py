# SPDX-License-Identifier: GPL-2.0-or-later
"""The M60-D1's signal connectors: what is plugged in, and what the TV makes of it.

`Cables` holds the cables and each HDMI port's picture and sound source and
writes them to the sx7video file (hardware/lumo-connectors.h). It also holds
the HDMI-CEC device at each HDMI port, which sim/sx7a_cec.py passes to the
controller, the copy protection that a source asks for (sim/sx7a_hdcp.py) and
its signal format (sim/sx7a_format.py). All of them survive a power cycle of
the board. `status` collects
what the receivers, the controller and the converter report about them,
without identity data. The host writes nothing but its own selections. A
report that a model is just changing is read again, up to READ_ATTEMPTS
times, and then left out.
"""

from dataclasses import dataclass
import os
import struct

from . import sx7a_cec, sx7a_format, sx7a_hdcp, sx7a_signals as signals


# hardware/lumo-connectors.h. The desktop drives cable power and five
# video and audio selections. Only the virtual board owns the observations.
CABLES = 0x6000
WIRES = struct.Struct("<4I")
SOURCES = 0x6010
GENERATORS = struct.Struct("<5I")
RECEIVERS = struct.Struct("<4I")
ROUTING = struct.Struct("<3I")
FRC = SOURCES + GENERATORS.size + RECEIVERS.size
EDGE_REPORT = struct.Struct("<IIQQ4I")
RX_EDGES = 0x6040
HDMI5_EDGES = 0x6080
DDC_LINES = 0x60c0
AVI_READ = 0x60d0
AVI_REPORT = struct.Struct("<I17s")
HDMI5_DDC = 0x6100
AUDIO_MODES = 0x6150
AUDIO_GENERATORS = struct.Struct("<5I")
HDMI5_STATUS = 0x6164
AUDIO_REPORT_OFFSET = 0x6170
AUDIO_REPORT = struct.Struct("<6IQ14s2xI")
# SX7Link and SX7DdcReport. Only derived capabilities cross this link.
CONTROLLER_DDC = 65656
DDC_REPORT = struct.Struct("=16I")
READ_ATTEMPTS = 4
SENSE = 0x09c00360
SELECT = 0x09c00376
SWITCH = (2, 0, 1, 3)


@dataclass(frozen=True)
class Socket:
    name: str
    devices: tuple[str, ...]
    bits: tuple[int, ...]


HDMI = tuple(Socket(f"HDMI {i + 1}", ("5 V test plug",), (1 << i,)) for i in range(5))
SOCKETS = (*HDMI,
           Socket("Component / AV", ("YPbPr cable", "Composite cable"), (1 << 5, 1 << 6)),
           Socket("Audio in · L/R", ("Stereo RCA cable",), (1 << 7,)),
           Socket("Audio out · L/R", ("Line input",), (1 << 8,)),
           Socket("Optical out", ("Optical receiver",), (1 << 9,)))
OPTICAL = len(SOCKETS) - 1
CHOICES = {b"A" + bytes([port, device]): (port, device)
           for port, socket in enumerate(SOCKETS) for device in range(len(socket.devices) + 1)}
CHOICES.update({struct.pack("<cBH", b"V", port, word): (port, word)
                for port, choices in enumerate(signals.SOURCES) for word in choices})
EMPTY = (0,) * len(SOCKETS)
PCM = tuple((rate, bits) for rate in (32000, 44100, 48000) for bits in (16, 20, 24))
# Sound formats of a source: 0 for none, then these. hardware/lumo-source.h
# has the same order. Compressed ones name their field in capabilities().
CODED = (("AC-3", "ac3", 48000), ("E-AC-3", "eac3", 192000))  # and their rate on the link
SOUNDS = len(PCM) + len(CODED)
SILENT = (0,) * len(HDMI)
NO_CEC = (sx7a_cec.NONE,) * len(HDMI)
AUDIO_CHOICES = {b"S" + bytes([port, mode]): (port, mode)
                 for port in range(len(SILENT)) for mode in range(SOUNDS + 1)}


def coded(mode):
    """The CODED entry of a sound format, or None for PCM and silence."""
    return CODED[mode - len(PCM) - 1] if mode > len(PCM) else None


def link_rate(mode):
    """Frames per second on the cable."""
    return coded(mode)[2] if coded(mode) else PCM[mode - 1][0]


def sound_name(mode):
    if entry := coded(mode):
        return f"{entry[0]} · 48 kHz"
    rate, bits = PCM[mode - 1]
    return f"{rate / 1000:g} kHz · {bits}-bit"


def sound_offered(caps, mode):
    """Whether the TV's EDID, as read by capabilities(), offers this format."""
    if entry := coded(mode):
        return caps.get(entry[1], 0) > 0
    return bool(caps.get("stereo", 0) & 1 << mode - 1)


def passive_plugs(wire):
    """Presence observations only, in the same connector order as the desktop."""
    for index, device in enumerate(wire.get("devices", ())):
        if index >= len(HDMI):
            socket = SOCKETS[index]
            yield socket.name, socket.devices[device - 1] if device else None


def _report(fd, layout, offset):
    """Unpack a report that a device model writes between two equal tags.

    Different tags mean that it is being written, so read again. The host
    can stop the writer halfway, and the window must not wait for that.
    A zero tag means that there is no report yet.
    """
    for _ in range(READ_ATTEMPTS):
        raw = os.pread(fd, layout.size, offset)
        if len(raw) != layout.size:
            return None
        report = layout.unpack(raw)
        if report[0] == report[-1] and os.pread(fd, 4, offset) == raw[:4]:
            return report if report[0] else None
    return None


def _edid_error(flags):
    # First failed check, from lumo-edid.h. Earlier engines omit it.
    if flags & 3 == 1:
        return {1: "Base header", 2: "Extension layout", 3: "Base checksum",
                4: "CTA checksum", 5: "CTA block length"}.get(flags >> 16)
    return None


def capabilities(fd, offset):
    """Read matching video and audio capabilities without identity data."""
    report = _report(fd, DDC_REPORT, offset)
    if not report or not report[1] & 2:
        return None
    _, flags, clock, pc, *maps, stereo, channels, speakers, _ = report
    vic, y420 = (sum(word << (32 * i) for i, word in enumerate(group))
                 for group in (maps[:4], maps[4:]))
    return dict(clock=clock, pc=pc, vic=vic, y420=y420, scdc=bool(flags & 256),
                y444=bool(flags & 64), y422=bool(flags & 128), pq=bool(flags & 16),
                rgb10=bool(flags & 2048), y444_10=bool(flags & 4096),
                y420_10=bool(flags & 8192), hdr_type1=bool(flags & 16384),
                hlg=bool(flags & 512), basic_audio=bool(flags & 1024), stereo=stereo,
                pcm=channels & 15, ac3=(channels >> 4) & 15, eac3=(channels >> 8) & 15, speakers=speakers)


def avi_read(video, key):
    """Decode only the packet the display CPU read for the current lock."""
    raw = os.pread(video, AVI_REPORT.size, AVI_READ)
    if len(raw) != AVI_REPORT.size:
        return None
    source, packet = AVI_REPORT.unpack(raw)
    if not source or source != key or os.pread(video, 4, AVI_READ) != raw[:4]:
        return None
    if packet[:3] != b"\x82\x02\x0d" or sum(packet) & 255:
        return dict(valid=False)
    return dict(valid=True, color=(packet[4] >> 5) & 3, aspect=(packet[5] >> 4) & 3,
                vic=packet[7] & 127, repeat=packet[8] & 15)


def audio_read(video, key, mode, kind=sx7a_format.HDMI):
    """Read the receiver independently of picture routing and of the PC's settings."""
    port = (key >> 16) - 1
    if not 0 <= port < 4 or not 1 <= mode <= SOUNDS:
        return None
    source = signals.SOURCES[port].get(key & 0xffff)
    report = _report(video, AUDIO_REPORT, AUDIO_REPORT_OFFSET)
    if not source or not report:
        return None
    _, lock, selected, n, cts, status, frames, packet, _ = report
    if lock != key or selected != mode:
        return None
    rate, bits = link_rate(mode), 0 if coded(mode) else PCM[mode - 1][1]
    # Rate code from IEC 60958-3, then bytes 1 and 2 of the InfoFrame. For
    # compressed sound these refer to the stream itself.
    code = {32000: 3, 44100: 0, 48000: 2, 192000: 14}[rate]
    r, depth = divmod(mode - 1, 3)
    body = bytes(2) if coded(mode) else bytes((0x11, (r + 1) * 4 + depth + 1))
    # Allow integer CTS rounding, including fractional-rate clocks and 4:2:0.
    expected = 128 * rate * cts
    valid = (0 < n < 1 << 20 and 0 < cts < 1 << 20 and status >> 8 == code
             and not status & 0xf0 and abs(sx7a_format.clock(source, kind) * n - expected) * 1_000_000 <= 25 * expected)
    if status & 1:
        valid &= (packet[:3] == b"\x84\x01\x0a" and sum(packet) & 255 == 0
                  and packet[4:6] == body and not any(packet[6:]))
    return dict(port=port + 1, mode=mode, rate=rate, depth=bits, n=n, cts=cts, frames=frames,
                valid=valid, packet_read=bool(status & 1), clock_read=bool(status & 2),
                rate_read=bool(status & 4), detector_read=bool(status & 8))


def converter_read(video, word, mode):
    """HDMI 5 reports integral kHz and color via a separate FRCX command."""
    source = signals.SOURCES[4].get(word)
    raw = os.pread(video, 4, HDMI5_STATUS)
    if not source or not 0 <= mode <= SOUNDS or len(raw) != 4:
        return None
    status = int.from_bytes(raw, "little")
    if status & 0xfffff != word | mode << 16:
        return None
    khz = (status >> 20) & 255
    color = (status >> 28) & 7
    valid = color == (1, 3, 2, 5)[source.color] and khz == (link_rate(mode) // 1000 if mode else 0)
    return dict(port=5, mode=mode, khz=khz, color=color, valid=valid, status_read=bool(status >> 31))


def converter_input(video):
    """Whether the converter shows HDMI 5, whose picture does not pass the main chip."""
    return ROUTING.unpack(os.pread(video, ROUTING.size, FRC))[0] == 6


def cadence(video, key):
    """Count vertical periods in the receiver's own clock domain."""
    offset = HDMI5_EDGES if key >> 16 == 5 else RX_EDGES
    if not (report := _report(video, EDGE_REPORT, offset)):
        return None
    _, source, edges, ns, observed, posted, ack, _ = report
    if key != source or edges < 2 or not ns or not 0 < observed <= edges or not ack <= posted <= observed:
        return None
    return dict(edges=edges, ns=ns, observed=observed, posted=posted, ack=ack,
                hz=(edges - 1) * 1_000_000_000 / ns)


def packet(port, device):
    if type(port) is not int or type(device) is not int or not 0 <= port < len(SOCKETS):
        raise ValueError("Unknown M60-D1 connector or device")
    if port < len(HDMI) and device in signals.SOURCES[port]:
        return struct.pack("<cBH", b"V", port, device)
    if not 0 <= device <= len(SOCKETS[port].devices):
        raise ValueError("Unknown M60-D1 connector or device")
    return b"A" + bytes([port, device])


def audio_packet(port, mode):
    if (type(port) is not int or type(mode) is not int
            or not 0 <= port < len(SILENT) or not 0 <= mode <= SOUNDS):
        raise ValueError("Unknown M60-D1 audio source or sound format")
    return b"S" + bytes([port, mode])


class Cables:
    """Cables and sources survive a simulated main-board power cycle."""

    def __init__(self, devices=EMPTY, audio=SILENT, cec=NO_CEC, hdcp=sx7a_hdcp.OPEN,
                 formats=sx7a_format.PLAIN):
        if len(devices) != len(SOCKETS):
            raise ValueError("Incomplete M60-D1 cable configuration")
        for i, device in enumerate(devices):
            packet(i, device)
        if not isinstance(audio, tuple) or len(audio) != len(SILENT):
            raise ValueError("Expected five HDMI audio selections")
        for i, mode in enumerate(audio):
            audio_packet(i, mode)
        sx7a_cec.check(cec)
        sx7a_hdcp.check(hdcp)
        sx7a_format.check(formats)
        self.devices = list(devices)
        self.audio = list(audio)
        self.cec = list(cec)
        self.hdcp = list(hdcp)
        self.formats = list(formats)

    def copy(self):
        """The same selections for another board."""
        return Cables(tuple(self.devices), tuple(self.audio), tuple(self.cec), tuple(self.hdcp),
                      tuple(self.formats))

    def publish(self, video):
        self.publish_audio(video)
        sx7a_hdcp.select(video, self.hdcp)
        sx7a_format.select(video, self.formats)
        sources = GENERATORS.pack(*(v if v > 1 else 0 for v in self.devices[:5]))
        if os.pwrite(video, sources, SOURCES) != len(sources):
            raise ValueError("Incomplete HDMI source selection")
        word = sum(1 << i if i < 5 else socket.bits[device - 1]
                   for i, (socket, device) in enumerate(zip(SOCKETS, self.devices, strict=True)) if device)
        if os.pwrite(video, struct.pack("<I", word), CABLES) != 4:
            raise ValueError("Incomplete cable connection")

    def publish_audio(self, video):
        if os.pwrite(video, AUDIO_GENERATORS.pack(*self.audio), AUDIO_MODES) != AUDIO_GENERATORS.size:
            raise ValueError("Incomplete HDMI audio selection")

    def publish_cec(self, link):
        """Put the CEC devices on the controller's wire. One without a cable is not there."""
        sx7a_cec.select(link, tuple(kind if plug else sx7a_cec.NONE
                                    for kind, plug in zip(self.cec, self.devices)))

    def connect(self, video, message):
        if message in AUDIO_CHOICES:
            port, mode = AUDIO_CHOICES[message]
            self.audio[port] = mode
            self.publish_audio(video)
            return
        port, device = CHOICES[message]
        self.devices[port] = device
        self.publish(video)

    def status(self, video, bus, display, link=None):
        result = {"devices": self.devices.copy()}
        if any(self.audio):
            result["audio_modes"] = self.audio.copy()
        if link is not None:
            # The controller runs in standby too, and so does the wire.
            result["cec"] = sx7a_cec.decode(_report(link, sx7a_cec.REPORT, sx7a_cec.REPORT_AT))
        if display:
            _, requests, events, flags = WIRES.unpack(os.pread(video, WIRES.size, CABLES))
            switch, = os.pread(bus, 1, SENSE)
            selected, = os.pread(bus, 1, SELECT)
            lines = int.from_bytes(os.pread(video, 4, DDC_LINES), "little")
            profiles = [capabilities(link, CONTROLLER_DDC + i * DDC_REPORT.size)
                        if link is not None and lines & (0x100 << i) else None for i in SWITCH]
            profiles.append(capabilities(video, HDMI5_DDC) if flags & 2 else None)
            # A missing capability copy alone says nothing about whether
            # the controller rejected a table. Require DDC on, valid low
            # and a stable rejection report from that same channel.
            errors = [None] * 4 + [_edid_error(flags)]
            if link is not None:
                for port, i in enumerate(SWITCH):
                    if lines & (0x10 << i) and not lines & (0x100 << i):
                        if report := _report(link, DDC_REPORT, CONTROLLER_DDC + i * DDC_REPORT.size):
                            errors[port] = _edid_error(report[1])
            if any(errors):
                result["edid_errors"] = errors
            result.update(
                sense=[bool(switch & (1 << i)) for i in SWITCH],
                hpd_request=[bool(requests & (1 << i)) if requests & (256 << i) else None for i in SWITCH],
                hpd=[bool(lines & (1 << i)) for i in SWITCH],
                ddc=[bool(lines & (16 << i)) for i in SWITCH],
                # The receiver uses this bit alongside HPD and DDC. A
                # concurrent capability copy can be unavailable even with
                # the bit high, so do not infer it from the parsed profile.
                edid_ready=[bool(lines & (256 << i)) for i in SWITCH],
                profiles=profiles,
                switch=SWITCH.index(selected) + 1 if selected in SWITCH else None,
                converter_events=events)
            clock5, read5, clock, read = RECEIVERS.unpack(os.pread(video, RECEIVERS.size, SOURCES + GENERATORS.size))
            # The four main inputs share a receiver. A sample from the
            # previous socket must never carry across a switch or replug.
            for name, main, converter in (("clock", clock, clock5), ("sampled", read, read5)):
                result[name] = [device > 1 and main == (((i + 1) << 16) | device)
                                for i, device in enumerate(self.devices[:4])]
                result[name].append(self.devices[4] > 1 and converter == self.devices[4])
            selected = (clock >> 16) - 1
            if 0 <= selected < 4 and result["clock"][selected]:
                # A guest can sample a source without ever routing it to
                # the panel. Keep this observation tied to the current lock.
                receiver = dict(port=selected + 1, sampled=result["sampled"][selected])
                if timing := cadence(video, clock):
                    receiver["cadence"] = timing
                if avi := avi_read(video, clock):
                    receiver["avi"] = avi
                receiver["hdr_read"] = sx7a_format.hdr_read(video, clock)
                result["receiver"] = receiver
                if report := audio_read(video, clock, self.audio[selected], self.formats[selected]):
                    result["audio"] = report
            if result["clock"][4]:
                converter = dict(port=5, sampled=result["sampled"][4])
                if timing := cadence(video, (5 << 16) | clock5):
                    converter["cadence"] = timing
                result["converter"] = converter
                if report := converter_read(video, clock5, self.audio[4]):
                    result["converter_status"] = report
            route, size, active = ROUTING.unpack(os.pread(video, ROUTING.size, FRC))
            if any(self.hdcp):
                result["hdcp"] = [(kind, *report) for kind, report in
                                  zip(self.hdcp, sx7a_hdcp.read(video), strict=True)]
            if any(self.formats):
                result["formats"] = self.formats.copy()
            result["route"] = {5: "main", 6: "converter"}.get(route)
            port = (active >> 16) - 1
            # A host disconnect immediately hides stale pictures. Observe
            # the receivers separately so unplug tests must also see them
            # release the *old* lock, measurement and routed picture.
            result["released"] = [
                not sense and i + 1 not in (clock >> 16, read >> 16, active >> 16)
                for i, sense in enumerate(result["sense"])
            ] + [not (clock5 or read5) and port != 4]
            if (0 <= port < 5 and route == (6 if port == 4 else 5)
                    and result["clock"][port] and result["sampled"][port]
                    and self.devices[port] == (active & 0xffff)):
                result["active"] = port + 1
                path = result["receiver" if port < 4 else "converter"]
                for field in ("cadence", "avi", "hdr_read"):
                    if field in path:
                        result[field] = path[field]
                if port < 4 and size:
                    # This is the size used by the firmware for its SSR
                    # setting. Interlaced height is in lines per field.
                    result["ssr"] = [size & 0xffff, size >> 16]
            if flags & 1:
                result["edid5"] = dict(valid=bool(flags & 2), uhd60=bool(flags & 4),
                                       uhd60_420=bool(flags & 8), pq=bool(flags & 16),
                                       hd120=bool(flags & 32))
        return result
