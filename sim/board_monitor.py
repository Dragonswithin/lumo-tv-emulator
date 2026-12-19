# SPDX-License-Identifier: GPL-2.0-or-later
"""Group passive hardware readings for the desktop. Never poll a guest driver."""

from functools import lru_cache
import os
import struct
from typing import NamedTuple

from . import sx7b_display as planes
from .amp import LOWEST_GAIN, MASTER_MUTE, gain
from .sx7_controller import CLOCK_HZ, PANEL

TOPICS = {"overview": "Overview", "controller": "Standby controller", "storage": "Storage",
          "display": "Display timing", "media": "Media processors",
          "gpu": "Graphics", "panel": "Panel output", "capture": "HDMI capture",
          "amp": "Amplifier", "i2c": "I²C devices", "network": "Network"}


class BootReport(NamedTuple):
    seconds: float
    divisor: int
    topics: dict


def snapshot(data, usb, elapsed_ns, divisor):
    """Keep only formatted counter readings, never guest buffers, files or input events."""
    return BootReport(elapsed_ns / 1e9, divisor,
                      {topic: tuple(describe(topic, data, usb)) for topic in TOPICS})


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
    bus = os.pread(link, 8, PANEL)
    if len(layers) != 20 or len(converter) != 32 or len(bus) != 8:
        raise ValueError("Incomplete panel observations")
    first, second, *spi = struct.unpack("<5I", layers)
    return PanelActivity(first & 3, second & 3, *spi, *struct.unpack("<8I", converter),
                         *struct.unpack("=2I", bus))


def _controller(data):
    stats = data["controller"]
    stops, restarts = data["power"]
    ticks = data["sockets"]["controller_ticks"]
    return ["C52 controller",
            f"Uploaded      {stats.loaded:,} B",
            f'Released      {"Yes" if stats.released else "No"}',
            f"Clock         {ticks / CLOCK_HZ:,.2f} s",
            f"Instructions  {stats.instructions:,}",
            f"ADC samples   {stats.adc_samples:,}",
            "", "Main board",
            f"Stops         {stops:,}",
            f"Restarts      {restarts:,}",
            f'Watchdog req. {data["watchdog_requests"]:,}',
            "", "Mailbox signals",
            f"ARM requests  {stats.requests:,}",
            f"ARM acks      {stats.acknowledgements:,}",
            f"C52 replies   {stats.responses:,}",
            f"C52 IRQs      {stats.interrupts:,}"]


def _panel(panel, sockets):
    primary = ("Off", "Page 1", "Page 2", "Dynamic")[panel.primary]
    overlay = ("Off", "Dynamic", "Unknown", "Startup")[panel.overlay]
    wire = sockets["cables"]
    route = {"main": "Receiver", "converter": "HDMI 5"}.get(wire.get("route"), "—")
    active = wire.get("active")
    return [f'Blanked       {"Yes" if sockets["screen_off"] else "No"}',
            f"Primary       {primary}",
            f"Overlay       {overlay}",
            f"Input path    {route}",
            f'HDMI routed   {active or "—"}',
            f"Video cover   {panel.cover_name}",
            f"Cover count   {panel.cover >> 8:,}",
            "", "Panel converter",
            f"Commands      {panel.commands:,}",
            f"Echoes        {panel.echoes:,}",
            f"Status reads  {panel.status_reads:,}",
            f"Reply bytes   {panel.reply_bytes:,}",
            f"Malformed     {panel.malformed:,}",
            f"Rejected      {panel.rejected:,}",
            f"Untracked     {panel.untracked:,}",
            "", "C52 panel bus",
            f"Reads         {panel.reads:,}",
            f"Writes        {panel.writes:,}",
            "", "Dimming SPI",
            f"Transfers     {panel.transfers:,}",
            f"Bytes         {panel.spi_bytes:,}",
            f"Ignored       {panel.ignored:,}"]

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


def _media(active):
    lines = []
    for name, label in (("display", "Display MIPS"), ("av", "AV MIPS")):
        lines.append(label)
        if not (stats := active.get(name)):
            lines.append("No counter report")
            continue
        lines.extend([f"IRQ raises    {stats.raises:,}",
                      f"Timer events  {stats.timers:,}",
                      f"Timer clears  {stats.timer_clears:,}"])
        if stats.coalesced:
            lines.append(f"Coalesced     {stats.coalesced:,}")
        lines.extend([f"Inbox reads   {stats.reads:,}",
                      f"Inbox clears  {stats.clears:,}"])
        if stats.ports:
            lines.extend(["", "AV registers", "Writes / queries / replies"])
            for i, (writes, requests, replies, replaced) in enumerate(stats.ports, 1):
                lines.append(f"Port {i}   {writes} / {requests} / {replies}")
                if replaced:
                    lines.append(f"Replaced      {replaced}")
        lines.append("")
    return lines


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


def _time(ms):
    return f"{ms / 1000:.3f} s" if ms else "—"


def _display(frame):
    irq = frame.irq
    if not frame.boundaries and not irq.enables and not frame.panel.boundaries:
        return ["Waiting for display timing"]
    state = ("enabled" if irq.enabled else "masked") if irq.enables or irq.disables else "—"
    lines = [f"Mixer edges    {frame.boundaries}",
             f"Mixer skipped  {frame.skipped}",
             f"Panel edges    {frame.panel.boundaries}",
             f"Panel clears   {frame.panel.cleared}",
             f"IRQ 116        {state}",
             f"IRQ rises      {irq.rises}",
             f"While masked   {irq.masked}",
             f"CPU accepted   {irq.accepted}"]
    if frame.panel.skipped:
        lines.insert(4, f"Panel skipped  {frame.panel.skipped}")
    for bit, (up, down) in enumerate(zip(frame.raised, frame.cleared, strict=True)):
        if up or down:
            lines.append(f"Source {bit} up/ack {up}/{down}")
    if irq.disables or frame.first_ms:
        lines.extend([f"First mask     {_time(irq.disable_ms)}",
                      f"Primary flip   {_time(frame.first_ms)}",
                      f"First unmask   {_time(irq.resume_ms)}"])
    return lines


def _capture(data):
    """The HDMI 5 converter and main receiver can both hold a lock."""
    wire = data["sockets"]["cables"]
    tone = data.get("tone")
    routed = wire.get("active")
    reports = {}
    if routed:
        reports[routed] = wire
    paths = ("converter", "receiver") if wire.get("route") == "converter" else ("receiver", "converter")
    for path in paths:
        if report := wire.get(path):
            reports.setdefault(report["port"], report)
    lines = []
    for port, report in reports.items():
        if lines:
            lines.append("")
        lines.extend(_input(data, port, report))
        if tone and tone.port == port == routed:
            if tone.interrupts:
                lines.append(f"AV messages  {tone.interrupts}")
            if port == 5:
                lines.append(f"Test only    {tone.rate / 1000:g} kHz · 16 bit")
            lines.append(f"Test loop    {tone.rate // 100} frames")
    return lines or ["Waiting for HDMI lock"]


def _input(data, port, report):
    sockets = data["sockets"]
    wire = sockets["cables"]
    route = "Converter" if port == 5 else "Receiver"
    lines = [f"HDMI {port} · {route}"]
    selected = wire.get("route") == ("converter" if port == 5 else "main")
    if port == wire.get("active"):
        lines.append("Routed to panel")
    elif selected and report.get("sampled"):
        lines.append("Selected · timing read")
        if panel := data.get("panel"):
            lines.append(f"Video cover   {panel.cover_name}")
        lines.append("No HDMI picture")
    elif report.get("sampled"):
        lines.append("Sampled · no panel route")
    else:
        lines.append("Clock locked · awaiting read")
    if selected and sockets.get("screen_off"):
        lines.append("Screen off")
    if timing := report.get("cadence"):
        lines.extend([f'Input rate   {timing["hz"]:.3f} Hz',
                      f'Edges        {timing["edges"]}',
                      f'Sampled      {timing["observed"]}'])
        if port != 5:
            lines.extend([f'IRQ posted   {timing["posted"]}',
                          f'IRQ cleared  {timing["ack"]}'])
    else:
        lines.append("Waiting for input timing")
    if port == 5:
        status = wire.get("converter_status") or {}
        if status.get("status_read"):
            lines.append("Status read" if status["valid"] else "Invalid status")
            if status["khz"]:
                lines.append(f'PCM status   {status["khz"]} kHz')
        else:
            lines.append("Awaiting status read")
    else:
        avi = report.get("avi") or {}
        lines.append("AVI valid" if avi.get("valid") else "AVI unconfirmed")
        audio = wire.get("audio")
        if audio and audio["port"] == port:
            lines.append(f'PCM {audio["rate"] / 1000:g} kHz · {audio["depth"]} bit')
            complete = all(audio[k] for k in ("valid", "packet_read", "clock_read", "rate_read", "detector_read"))
            lines.append("Audio data read" if complete else "Audio read incomplete")
    return lines


def _amplifier(amp):
    if not amp:
        return ["Waiting for TAS5707"]

    def setting(code):
        if code <= LOWEST_GAIN:
            return f"{code:#04x} · {gain(code):g} dB"
        return "0xff · Mute" if code == MASTER_MUTE else f"{code:#04x} · Reserved"

    masks = ("Off", "Channel 1", "Channel 2", "Both")
    first, second = amp["channels"]
    lines = ["TAS5707 controls",
             f'Master      {setting(amp["master"])}',
             f"Channel 1   {setting(first)}",
             f"Channel 2   {setting(second)}",
             f'Soft mute   {masks[amp["soft_mute"]]}',
             f'Shutdown    {"Yes" if amp["shutdown"] else "No"}',
             f'Trim        {amp["trim"]}']
    if not (counts := amp.get("transfers")):
        return lines + ["No configuration report"]

    # SLOS556B tables 9, 13 and 14. These are register settings only.
    align, depth = divmod(amp["serial"], 3)
    serial = ("Right-justified", "I²S", "Left-justified")[align] if align < 3 else "Reserved"
    size = f"{16 + 4 * depth} bits" if align < 3 else "—"
    index = amp["slew"]
    slew = f"{(512, 1024, 2048, 256)[index]:,} steps" if index < 4 else "Reserved"
    return lines + [f'Fine gain   {amp["fine"] / 8:g} dB',
                    f"Serial      {serial}",
                    f"Word size   {size}",
                    f"Slew        {slew}",
                    "", "I²C transfers",
                    f"Writes        {counts.writes:,}",
                    f"Reads         {counts.reads:,}",
                    f"Stops         {counts.stops:,}",
                    f"Rejected      {counts.rejected:,}",
                    "", "Register activity",
                    f"Trims         {counts.trims:,}",
                    f"Mute writes   {counts.mute:,}",
                    f"Gain writes   {counts.volume:,}",
                    f"Biquads       {counts.filters:,}",
                    f"Partial       {counts.partial:,}",
                    f"Unsupported   {counts.unsupported:,}"]


def _graphics(gpu):
    primary, overlay = gpu["flips"]
    lines = [f"Primary flips  {primary}",
             f"Overlay flips  {overlay}",
             f'GPU passes     {gpu["passes"]}',
             f'Clears         {gpu["clears"]}',
             f'Rect groups    {gpu["rectangles"]}',
             f'Tri groups     {gpu["triangles"]}',
             f'Combined       {gpu["combined"]}',
             f'General shader {gpu["programs"]}',
             f'Rejected       {sum(gpu["rejected"].values())}']
    lines.extend(f"  {key:<13}{n}" for key, n in gpu["rejected"].items())
    return lines


def _devices(data):
    light = data["sockets"]["light"]
    lines = []
    if light:
        lines.extend([f'JSA1130 init   {light["inits"]}',
                      f'Register reads {light["reads"]}',
                      f'Full samples   {light["samples"]}',
                      f'Rejected       {light["rejected"]}'])
        if light.get("measured") is not None:
            lines.append(f'Last sample    {light["measured"]}')
    if amp := data["sockets"]["amplifier"]:
        left, right = amp["channels"]
        lines.extend([f'TAS5707 trim   {amp["trim"]}', f'Channel levels {left}/{right}',
                      f'Blocked mask   {amp["blocked"]:#04x}'])
    missing = data["missing_i2c"]
    if missing:
        lines.append("No responder     Write/read")
        lines.extend(f"i2c-{bus} · {addr:#04x}     {w}/{r}" for bus, addr, w, r in missing)
    else:
        lines.append("No unanswered starts")
    return lines


def _storage(data, usb):
    io = data["card_io"]
    lines = ["eMMC · last sample"]
    if io is None:
        lines.append("Waiting for card counters")
    elif not (io.reads or io.writes or io.read_errors or io.write_errors):
        lines.append("No transfers reported")
    else:
        lines.extend([f"Reads          {io.reads:,}",
                      f"Bytes read     {io.read_bytes:,}",
                      f"Writes         {io.writes:,}",
                      f"Bytes written  {io.written_bytes:,}",
                      f"Read errors    {io.read_errors:,}",
                      f"Write errors   {io.write_errors:,}"])
    lines.append("USB · read only")
    for i, (kind, reads) in enumerate(zip(usb, data["usb_reads"], strict=True), 1):
        lines.append(f"USB {i}  " + ("Disconnected" if kind == "empty" else f"{kind} · {reads:,} reads"))
    return lines


def _network(net):
    if not net or net["mode"] == "offline":
        return ["Offline · no host networking"]
    if not net["links"]:
        return ["Standby · uplink stopped"]
    lines = []
    for kind, link in net["links"].items():
        name = "Ethernet" if kind == "ethernet" else "Wi-Fi"
        lines.append(f'{name:<11} {link["state"]}')
        if "sent" in link:
            lines += [f'  Frames    {link["sent"]:,} out / {link["received"]:,} in',
                      f'  DHCP/DNS  {link["dhcp"]} / {link["dns"]}',
                      f'  Internet  {link["outbound"]:,} out / {link["inbound"]:,} in',
                      f'  Filtered  {link["filtered"]:,}']
    return lines


def describe(topic, data, usb):
    if topic == "controller":
        return _controller(data)
    if topic == "storage":
        return _storage(data, usb)
    if topic == "display":
        return _display(data["timing"])
    if topic == "media":
        return _media(data["media"])
    if topic == "panel":
        if data.get("standby"):
            return ["Standby · panel off"]
        return _panel(data["panel"], data["sockets"])
    if topic == "capture":
        return _capture(data)
    if topic == "amp":
        if data.get("standby"):
            return ["Standby · amplifier off"]
        return _amplifier(data["sockets"]["amplifier"])
    if topic == "gpu":
        return _graphics(data["graphics"])
    if topic == "i2c":
        return _devices(data)
    if topic == "network":
        return _network(data.get("network"))
    sockets = data["sockets"]
    if probe := data.get("test"):
        a, b = probe["adc"]
        lines = [f"ADC 2 / 3   {a} / {b}", f'IR edges    {probe["edges"]}']
        if probe["sample"] is not None:
            lines.append(f'Light read  {probe["sample"]}')
    else:
        gpu = data["graphics"]
        primary, overlay = gpu["flips"]
        lines = [f'C52 clock   {sockets["controller_ticks"] / CLOCK_HZ:.1f} s',
                 f'Watchdog    {data["watchdog_requests"]} requests',
                 f"Plane flips {primary} / {overlay}",
                 f'GPU passes  {gpu["passes"]}',
                 f'GPU clears  {gpu["clears"]}']
        if io := data.get("card_io"):
            if io.read_errors or io.write_errors:
                lines.append("eMMC errors · See Storage")
            elif io.reads or io.writes:
                lines.append(f"eMMC R/W    {io.reads:,} / {io.writes:,}")
        for i, count in enumerate(data["usb_reads"]):
            if usb[i] != "empty":
                lines.append(f"USB {i+1}       {count} reads")
        if gpu["rejected"]:
            lines.append(f'Rejected    {sum(gpu["rejected"].values())} · Graphics')
        if raw := sockets.get("light"):
            last = raw.get("measured")
            lines.append(f'Light read  {last if last is not None else "—"}')
    if amp := sockets["amplifier"]:
        if amp["shutdown"]:
            state = "shutdown"
        elif amp["soft_mute"] or amp["master"] == MASTER_MUTE:
            state = "mute"
        else:
            state = "reserved" if amp["master"] > LOWEST_GAIN else "on"
        lines.append(f'TAS5707     {amp["master"]:#04x} · {state}')
    return lines
