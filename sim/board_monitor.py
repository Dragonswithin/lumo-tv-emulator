# SPDX-License-Identifier: GPL-2.0-or-later
"""Turn one `Machine.observe()` into the text of the board monitor.

`describe` formats a topic from readings that were already taken, and
`snapshot` keeps the formatted text of a boot that has ended. The readings
come from sim/machine.py, sim/board_counters.py and the device modules.
sim/optical.py, sim/backlight.py and sim/picture_color.py word their own readings. Nothing here
polls a guest driver or keeps guest memory.
"""
from typing import NamedTuple

from . import backlight, optical, pcm, picture_color, sound_path, sx7a_cables as cables, sx7a_format, sx7a_hdcp, sx7a_signals as signals
from . import core_speed, readback, sx7a_latches, sx7a_ledger, sx7a_pman
from .amp import LOWEST_GAIN, MASTER_MUTE, gain
from .sx7_controller import CLOCK_HZ
from .sx7a_cec import lines as cec_lines

TOPICS = {"overview": "Overview", "controller": "Standby controller", "storage": "Storage",
          "startup": "Startup timing", "display": "Display timing", "arm": "ARM cores",
          "media": "Media processors",
          "memory": "Memory and registers",
          "gpu": "Graphics", "panel": "Panel output", "capture": "HDMI capture", "cec": "HDMI-CEC",
          "amp": "Amplifier", "sound": "Sound processing", "optical": "Optical output",
          "i2c": "I²C devices", "network": "Network",
          "limits": "Model limits"}


class BootReport(NamedTuple):
    seconds: float  # session time on the scaled host clock
    divisor: int
    topics: dict
    stop_seconds: float | None = None  # C52 clock at this boot's actual stop


def snapshot(data, usb, elapsed_ns, divisor, *, previous_stops):
    """Keep only formatted counter readings, never guest buffers, files or input events."""
    # The controller retains only the most recent stop. A release can
    # follow it, but a second stop overwrites the boot's request times.
    stops = (data["power"][0] - previous_stops) & 0xffffffff
    if stops != 1:
        data = dict(data, power_trace=None)
    topics = {topic: tuple(describe(topic, data, usb, stopped_divisor=divisor)) for topic in TOPICS}
    if stops != 1:
        note = (f"Controller recorded {stops:,} stops since launch.",
                "No matching watchdog times for this boot.", "")
        for name in ("startup", "controller"):
            topics[name] = note + topics[name]
    trace = data.get("power_trace")
    stopped = trace.stopped_at / CLOCK_HZ if trace and trace.signal and trace.stopped_at else None
    return BootReport(elapsed_ns / 1e9, divisor, topics, stopped)


def _watchdog_period(count, first, other=None, stop=0, *, boot=None):
    if boot:
        noun = "request" if count == 1 else "requests"
        lines = [f"{boot:<14}{count:,} watchdog {noun}"]
    else:
        lines = [f"25 s requests {count:,}"]
    if count:
        lines.append(f"First request {first / CLOCK_HZ:,.3f} s")
    if other and other.count:
        lines.extend([f"Other intervals {other.count:,}",
                      f"First other   {other.first_seconds} s at {other.first_at / CLOCK_HZ:,.3f} s"])
        if other.count > 1:
            lines.append(f"Last other    {other.last_seconds} s at {other.last_at / CLOCK_HZ:,.3f} s")
        # Report a measured gap, never an inferred deadline. A mailbox
        # delivery does not tell us if the controller armed its watchdog.
        if count and first >= other.last_at:
            lines.append(f"{other.last_seconds} s to 25 s    {(first - other.last_at) / CLOCK_HZ:,.3f} s")
        elif not count and stop >= other.last_at and stop:
            lines.append(f"{other.last_seconds} s to stop    {(stop - other.last_at) / CLOCK_HZ:,.3f} s")
    return lines


def _pacing(pace, stopped):
    if stopped:
        lines = [f"Peak lag      {pace.stopped_peak_ms / 1000:,.3f} s"]
        total = pace.stopped_delay_ms
    else:
        lines = [f"C52 lag       {pace.lag_ms / 1000:,.3f} s",
                 f"Peak lag      {pace.peak_ms / 1000:,.3f} s"]
        total = pace.delay_ms
    if total is not None:
        lines.append(f"Board delay   {total / 1000:,.3f} s")
    return lines


def _controller(data, stopped=False):
    stats = data["controller"]
    stops, restarts = data["power"]
    ticks = data["sockets"]["controller_ticks"]
    lines = ["C52 controller",
             f"Uploaded      {stats.loaded:,} B",
             f'Released      {"Yes" if stats.released else "No"}',
             f"Clock         {ticks / CLOCK_HZ:,.2f} s",
             f"Instructions  {stats.instructions:,}",
             f"ADC samples   {stats.adc_samples:,}",
             "", "Main board",
             f"Stops         {stops:,}",
             f"Restarts      {restarts:,}",
             f'Watchdog req. {data["watchdog_requests"]:,}']
    if "front_light" in data:
        lines.append(f'Front light   {"On" if data["front_light"] else "Off"}')
    if trace := data.get("power_trace"):
        if trace.signal:
            lines.extend([f"Stop signal   {trace.edge}", f"Stopped at    {trace.stopped_at / CLOCK_HZ:,.3f} s"])
            if trace.requests:
                lines += _watchdog_period(trace.requests.stopped, trace.requests.first_before_stop,
                                          trace.stopped_intervals, trace.stopped_at, boot="Stopped boot")
            if 0 < trace.watchdog_before_stop <= trace.stopped_at:
                gap = (trace.stopped_at - trace.watchdog_before_stop) / CLOCK_HZ
                lines.append(f"Request to stop {gap:,.3f} s")
        if trace.started_at:
            lines.append(f"Restarted at  {trace.started_at / CLOCK_HZ:,.3f} s")
        if not stopped and trace.requests and stops == restarts:
            lines += _watchdog_period(trace.requests.current, trace.requests.first_at,
                                      trace.running_intervals, boot="Running boot")
        if not stopped and trace.watchdog_at and stops == restarts:
            lines.append(f"Last request  {trace.watchdog_at / CLOCK_HZ:,.3f} s")
        if trace.pacing:
            lines += _pacing(trace.pacing, stopped or stops != restarts)
    lines += ["", "Mailbox signals",
              f"ARM requests  {stats.requests:,}",
              f"ARM acks      {stats.acknowledgements:,}",
              f"C52 replies   {stats.responses:,}",
              f"C52 IRQs      {stats.interrupts:,}"]
    return lines


def _panel(panel, sockets, controls=None, gates=None, light=None, unset=None, power=None, cut=False,
           colors=None, formats=None, line=None, factor=1):
    primary = ("Off", "Page 1", "Page 2", "Dynamic")[panel.primary]
    overlay = ("Off", "Dynamic", "Dynamic 720p", "Startup")[panel.overlay]
    wire = sockets["cables"]
    route = {"main": "Receiver", "converter": "HDMI 5"}.get(wire.get("route"), "—")
    active = wire.get("active")
    lines = [f'Blanked       {"Yes" if sockets["screen_off"] else "No"}',
             f"Primary       {primary}",
             f"Overlay       {overlay}",
             f"Input path    {route}",
             f'HDMI routed   {active or "—"}',
             picture_color.format_line(formats),
             f"Video cover   {panel.cover_name}",
             f"Cover count   {panel.cover >> 8:,}"]
    if unset is not None:
        lines.append(f'Main scaler   {"Not set up" if unset else "Set up"}')
    if power is not None:
        lines.append(f'Converter     {"Held in reset" if power.held else "Running"}')
        lines.append(f'Resets        {power.releases:,}')
        lines.append(f'Panel power   {"On" if power.on else "Off"}')
        if cut and power.on:
            lines.append("Power was cut with the panel on")
        lines.append(f'Lamps set for {f"{power.lamps} Hz" if power.lamps else "—"}')
    if line is not None:
        needed = "" if not line.wrong else (
            f", {line.needed} needed" if line.lanes != line.needed else ", not measured since the change")
        lines.append(f'Lanes         {line.lanes or "Not named"}{needed}')
        lines.append(f"Flash writes  {line.flash_writes:,}")
    if factor != 1:
        lines.append(f"Graphics      At {factor:.0%} in the converter")
    if controls is not None:
        for name, index, state in (("Primary", 0 if controls.direct else 2, controls.primary),
                                   ("Overlay", 1, controls.overlay)):
            lines.extend(["", f"{name} · plane {index}",
                          f"Global/local  {int(state.global_on)} / {int(state.local_on)}",
                          f"Source select {state.source}",
                          f"Alpha blend   {state.alpha}",
                          f"Opacity override {state.override}", state.key_request])
            if state.post_alpha is not None:
                lines.append(f"Post alpha    {int(state.post_alpha)}")
    if gates:
        lines.extend(["", "Overlay writes", "CPU       Global/local · Both on/off"])
        for cpu, row in gates.items():
            lines.append(f"{cpu:<10}{row.global_writes:,} / {row.local_writes:,} · "
                         f"{row.both_on:,} / {row.both_off:,}")
        lines.append("With full overlay latched")
        for cpu, row in gates.items():
            lines.append(f"{cpu:<10}{row.full_global:,} / {row.full_local:,} · "
                         f"{row.full_on:,} / {row.full_off:,}")
    lines += ["", "Backlight", *backlight.lines(light), "", "Picture settings", *picture_color.lines(colors)]
    lines += ["", "Panel converter",
              f"Commands      {panel.commands:,}",
              f"Echoes        {panel.echoes:,}",
              f"Status reads  {panel.status_reads:,}",
              f"Reply bytes   {panel.reply_bytes:,}",
              f"Malformed     {panel.malformed:,}",
              f"Rejected      {panel.rejected:,}",
              f"Untracked     {panel.untracked:,}"]
    if activity := panel.activity:
        lines.extend([f"Placeholders  {activity.placeholders:,}",
                      f"Watchdog polls {activity.watchdog_queries:,}",
                      f"Main requests {activity.main_requests:,}",
                      f"HDMI 5 requests {activity.hdmi5_requests:,}",
                      f"Timing reads  {activity.timing_reads:,}",
                      f"Signal reads  {activity.signal_reads:,}"])
    if osd := panel.osd:
        plane = {None: "—", False: "Off", True: "On"}[osd.plane]
        source = "—" if osd.source is None else osd.source
        lines.extend(["", "Converter OSD requests", f"Plane        {plane}",
                      f"On / off     {osd.on:,} / {osd.off:,}",
                      f"Last source  {source}", f"Source calls {osd.sources:,}",
                      f"Blank calls  {osd.blanks:,}"])
        if osd.off:
            lines.append(f"Last off     {osd.off_ms / 1000:.3f} s ARM")
        if osd.on:
            lines.append(f"Last on      {osd.on_ms / 1000:.3f} s ARM")
    lines += ["", "C52 panel bus",
              f"Reads         {panel.reads:,}",
              f"Writes        {panel.writes:,}",
              "", "Dimming SPI",
              f"Transfers     {panel.transfers:,}",
              f"Bytes         {panel.spi_bytes:,}",
              f"Ignored       {panel.ignored:,}"]
    return lines


def _media(active, decoder=None):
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
    if decoder:
        d = decoder
        lines.extend(["H.264 decoder · estimates",
                      f"Capacity      {d.blocks_s:,} blocks/s",
                      f"Video bus     {d.bus_mb_s:,} MB/s",
                      f"Scan-out      {d.scan_bytes_s / 1e6:,.2f} MB/s",
                      f"Decode calls  {d.requests:,}",
                      f"Pending       {d.pending}",
                      f"Completed     {d.completed:,}",
                      f"Frames ready  {d.ready:,}",
                      f"End replies   {d.ends:,}",
                      f"Cancelled     {d.cancelled:,}"])
        if d.shared_mb_s:
            lines.extend([f"Shared bus    {d.shared_mb_s:,} MB/s",
                          f"Graphics load {d.graphics_bytes_s / 1e6:,.2f} MB/s",
                          f"Added delay   {d.graphics_ns / 1e6:,.3f} ms from graphics"])
        if d.skipped or d.filtered or d.rejected:
            lines.extend([f"Skip requests {d.skipped:,}",
                          f"Filtered out  {d.filtered:,}",
                          f"Rejected      {d.rejected:,}"])
        if d.requests or d.skipped or d.filtered:
            lines.append("AV virtual clock" if d.av_clock else "Host clock · rebuild CPU engines")
        if d.completed:
            lines.extend([f"Input reads   {d.input_bytes:,} B",
                          f"Left in ring  {d.remaining_bytes:,} B at last picture",
                          f"Ref. reads    {d.reference_bytes:,} B",
                          f"Frame writes  {d.output_bytes:,} B",
                          f"Core time     {d.core_ns / 1e6:,.3f} ms",
                          f"Bus time      {d.bus_ns / 1e6:,.3f} ms",
                          f"  From scan   {d.scan_ns / 1e6:,.3f} ms",
                          f"Queue wait    {d.wait_ns / 1e6:,.3f} ms",
                          f"Last picture  {d.last_ns / 1e6:,.3f} ms",
                          f"Peak picture  {d.peak_ns / 1e6:,.3f} ms",
                          f"Worker late   {d.late_ns / 1e6:,.3f} ms max"])
            if d.rated:
                lines.append(f"Over one source frame period  {d.over_period:,} of {d.rated:,}")
    return lines


# What the models raise on each line. The GPU's lines are its driver's jobs
# and faults. The lines between cores are numbered like Linux's IPIs.
ARM_LINES = {**{n: f"Core signal {n}" for n in range(16)}, 29: "Core timers",
             32: "AV call", 33: "AV call ack", 34: "AV return", 35: "AV return ack",
             36: "GPU pixel 0", 37: "GPU pixel 0 MMU", 38: "GPU pixel 1", 39: "GPU pixel 1 MMU",
             40: "GPU geometry", 41: "GPU geometry MMU", 43: "GPU pixel 2", 92: "GPU pixel 2 MMU",
             93: "GPU pixel 3", 94: "GPU pixel 3 MMU",
             45: "Display call", 46: "Display call ack", 47: "Display return", 48: "Display return ack",
             50: "EHCI 0", 51: "EHCI 1", 57: "Board timer", 59: "SD host 1", 61: "Ethernet",
             62: "eMMC", 64: "Input pins", 74: "Stream DMA 0", 75: "Stream DMA 1",
             80: "Controller event", 81: "Controller reply", 82: "I²C 0", 83: "I²C 1",
             84: "I²C 2", 117: "I²C 3", 85: "UART 1", 86: "UART 2", 87: "UART 3", 116: "Mixer",
             122: "xHCI"}


def _arm(counts, seconds):
    """Two readings give the rates that /proc/interrupts shows on a TV."""
    lines = [f"Board time    {seconds:,.3f} s", ""]
    if not counts:
        return [*lines, "No interrupts accepted"]
    return lines + [f"{line:>3}  {ARM_LINES.get(line, 'Not modeled'):<18}{count:>12,}"
                    for line, count in sorted(counts.items())]


def _time(ms):
    return f"{ms / 1000:.3f} s" if ms else "—"


def _locks(bits):
    main = bits & 15
    ports = []
    if 1 <= main <= 4:
        ports.append(f"{main} " + ("read" if bits & 16 else "locked"))
    if bits & 32:
        ports.append("5 " + ("read" if bits & 64 else "locked"))
    return ", ".join(ports) or "None"


def _startup(data, stopped_divisor):
    """Pair times at serviced edges. The two clocks have different origins."""
    stopped = stopped_divisor is not None
    if data.get("standby") and not stopped:
        return ["Standby · see Last boot"]
    frame = data["timing"]
    lines = ["First mixer observations", "               ARM s     C52 s"]
    for event in sorted(frame.startup, key=lambda row: row.arm_ns):
        ticks = f"{event.c52_ticks / CLOCK_HZ:.3f}" if event.c52_ticks else "—"
        lines.append(f"{event.label:<13}{event.arm_ns / 1e9:>8.3f}  {ticks:>8}")
    if not frame.startup:
        lines = ["No startup frames recorded"]
    primary = frame.primary
    if frame.irq.disables:
        lines += ["", "First IRQ 116 mask", f"Mask start     {frame.irq.disable_ms / 1000:.3f} s ARM"]
        if frame.interval:
            lines.append(f"Mask length    {frame.interval.duration_ns / 1e9:.3f} s ARM")
        elif not frame.irq.enabled and frame.irq.disables == 1:
            lines.append("IRQ 116 still masked")
    if primary:
        phase = ("before mask", "while masked", "after unmask")[primary.phase]
        lines.append(f"Primary flip   {phase}")
        if frame.interval and primary.arm_ns < (1 << 32) * 1_000_000:
            resume = frame.irq.resume_ms * 1_000_000 + frame.irq.resume_subms_ns
            delta = primary.arm_ns - resume
            lines.append(f"From unmask    {delta / 1e6:+,.3f} ms ARM")
    if (ack := frame.irq.unmask_to_ack_ns) is not None:
        lines.append(f"Unmask to ack  {ack / 1e3:,.3f} µs ARM")
    masked = frame.interval.private_acks if frame.interval else ()
    if frame.private_acks and (masked or any(frame.private_acks)):
        lines += ["", "ARM private timer · IRQ 29", "CPU     Boot total    In mask"]
        for i, total in enumerate(frame.private_acks):
            count = f"{masked[i]:,}" if masked else "—"
            lines.append(f"{i:<4}{total:>14,}{count:>11}")
    trace = data.get("power_trace")
    if trace and trace.pacing:
        lines += ["", "Controller pacing", *_pacing(trace.pacing, stopped)]
    if not trace or not trace.requests:
        return lines
    lines += ["", "Watchdog requests · C52 seconds"]
    # A release can arrive before the host finishes collecting a stopped
    # board. Only the saved counters describe the boot that produced its pixels.
    if stopped:
        lines += _watchdog_period(trace.requests.stopped, trace.requests.first_before_stop,
                                  trace.stopped_intervals, trace.stopped_at)
        lines += [f"{trace.edge} at {trace.stopped_at / CLOCK_HZ:,.3f} s"]
        if trace.startup_reset:
            note = ["Reset after a 40 s request and before any 25 s request."]
            if stopped_divisor < 4:
                note.append("For comparison, start a fresh copy at 1/4× guest speed.")
            lines = [*note, "", *lines]
    else:
        lines += _watchdog_period(trace.requests.current, trace.requests.first_at, trace.running_intervals)
    return lines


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
    settings = []
    if mode := frame.raster:
        settings.extend([f"Active area    {mode.active}", f"Mixer total    {mode.total}"])
    if frame.panel.totals:
        x, y = frame.panel.totals
        settings.append(f"Panel total    {x} × {y}")
    if frame.panel.pll_base_hz:
        settings.append(f"PLL base       {frame.panel.pll_base_hz / 1_000_000:g} MHz")
    if frame.panel.processor_millihz and frame.panel.panel_millihz:
        settings.extend([f"Processor A    {frame.panel.processor_millihz / 1000:.3f} Hz",
                         f"Panel clock    {frame.panel.panel_millihz / 1000:.3f} Hz"])
    elif settings or frame.panel.panel_millihz:
        settings.append("Panel clock    60 Hz · provisional")
    if frame.picture_millihz:
        settings.append(f"Picture mixer  {frame.picture_millihz / 1000:.3f} Hz")
    if frame.menu_millihz:
        settings.append(f"Menu layer     {frame.menu_millihz / 1000:.3f} Hz")
    if settings:
        lines[:0] = [*settings, ""]
    for bit, (up, down) in enumerate(zip(frame.raised, frame.cleared, strict=True)):
        if up or down:
            lines.append(f"Source {bit} up/ack {up}/{down}")
    if irq.disables or frame.first_ms:
        lines.extend([f"First mask     {_time(irq.disable_ms)}",
                      f"Primary flip   {_time(frame.first_ms)}",
                      f"First unmask   {_time(irq.resume_ms)}",
                      f"Masked pulses  {irq.disabled_pulses}",
                      f"First CPU ack  {_time(irq.first_ack_ms)}",
                      f"Post-mask ack  {_time(irq.resume_ack_ms)}"])
        if (delay := irq.unmask_to_ack_ns) is not None:
            lines.extend([f"Unmask to ack  {delay / 1000:,.3f} µs",
                          f"New IRQ rises  {irq.rises_to_ack} before ack"])
        elif irq.resume_ms and irq.resume_ack_ms >= irq.resume_ms:
            lines.append(f"Unmask to ack  {irq.resume_ack_ms - irq.resume_ms} ms")
    if start := frame.interval:
        lines.extend(["", "First masked interval",
                      f"ARM duration   {start.duration_ns / 1e6:,.3f} ms",
                      f"Mixer edges    {start.boundaries:,}",
                      f"Mixer skipped  {start.skipped:,}",
                      f"Still pending  {start.pending:,}",
                      f"Panel edges    {start.panel_edges:,}",
                      f"Panel skipped  {start.panel_skipped:,}",
                      f"Still latched  {start.panel_latched:,}",
                      f"Panel clears   {start.panel_cleared:,}",
                      f"HDMI at mask   {_locks(start.before)}",
                      f"At unmask      {_locks(start.after)}"])
        if start.receivers is not None and irq.disabled_pulses:
            lines.extend(["", "Masked IRQ samples", f"Pulses         {irq.disabled_pulses:,}"])
            if any(locked for locked, _ in start.receivers):
                lines.append("Input       Lock / matching read")
                lines.extend(f"HDMI {port}      {locked:,} / {matched:,}"
                             for port, (locked, matched) in enumerate(start.receivers, 1) if locked)
            else:
                lines.append("No lock at sampled pulses")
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
        if port == routed and wire.get("audio_modes", [0] * 5)[port - 1]:
            amp = data["sockets"].get("amplifier")
            levels = pcm.levels(amp)
            if levels:
                left, right = levels[0]
                channels = "L + R" if left and right else "L" if left else "R"
                lines.append(f"Amp enabled  {channels}")
            else:
                lines.append("Amp inactive · See Amplifier" if amp else "Waiting for amplifier")
            if av := data.get("media", {}).get("av"):
                lines.append(f"AV replies   {sum(row[2] for row in av.ports):,} · all ports")
            if "tone" not in data:
                lines.append("Guest PCM output unverified")
        if tone and tone.port == port == routed:
            if tone.interrupts:
                lines.append(f"AV messages  {tone.interrupts}")
            if port == 5:
                lines.append(f"Test only    {tone.rate / 1000:g} kHz · 16 bit")
            lines.append(f"Test loop    {tone.rate // 100} frames")
    # A connected source can be held off before any receiver produces
    # a clock report. Keep the active input first, even with many cables.
    for index, device in enumerate(wire.get("devices", ())[:len(cables.HDMI)]):
        if device and index + 1 not in reports:
            if lines:
                lines.append("")
            lines.extend(_awaiting_lock(wire, index, device))
    return lines or ["Waiting for HDMI lock"]


def _awaiting_lock(wire, index, device):
    port = index + 1
    path = "Converter" if port == 5 else "Receiver"
    lines = [f"HDMI {port} · {path}", "5 V test plug · no clock" if device == 1 else "Waiting for HDMI lock"]
    if port == 5:
        if edid := wire.get("edid5"):
            lines.append("EDID          Valid" if edid["valid"] else "EDID          Unavailable")
    elif "edid_ready" in wire:
        selected = f'HDMI {wire["switch"]}' if wire["switch"] else "—"
        lines.extend([f"Input switch  {selected}",
                      "5 V sense     " + ("High" if wire["sense"][index] else "Low"),
                      "Hot plug      " + ("High" if wire["hpd"][index] else "Low"),
                      "DDC           " + ("Enabled" if wire["ddc"][index] else "Disabled"),
                      "EDID          " + ("Valid" if wire["edid_ready"][index] else "Unavailable")])
    if wire.get("edid_errors") and (error := wire["edid_errors"][index]):
        lines.append(f"Failed check  {error}")
    return lines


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
            # lumo-video.h requires a new unblank after the main receiver
            # loses lock. The last reported cover can still say Clear.
            if port != 5 and (panel.cover & 255) == 1 and not sockets.get("screen_off"):
                lines.append("Model requires a fresh clear")
        lines.append("No HDMI picture")
    elif report.get("sampled"):
        lines.append("Sampled · no panel route")
    else:
        lines.append("Clock locked · awaiting read")
    if selected and sockets.get("screen_off"):
        lines.append("Screen off")
    if port <= sx7a_hdcp.PORTS and "hdcp" in wire:
        lines.append(sx7a_hdcp.line(*wire["hdcp"][port - 1]))
    form = wire.get("formats", sx7a_format.PLAIN)[port - 1]
    if devices := wire.get("devices"):
        if signal := signals.SOURCES[port - 1].get(devices[port - 1]):
            profiles = wire.get("profiles")
            lines.extend(signal.link_report(profiles[port - 1] if profiles else None, form))
    if timing := report.get("cadence"):
        lines.extend([f'Input rate   {timing["hz"]:.3f} Hz',
                      f'Edges        {timing["edges"]}',
                      f'Sampled      {timing["observed"]}'])
        if port != 5:
            lines.extend([f'IRQ posted   {timing["posted"]}',
                          f'IRQ cleared  {timing["ack"]}'])
    else:
        lines.append("Waiting for input timing")
    mode = wire.get("audio_modes", [0] * 5)[port - 1] if form != sx7a_format.DVI else 0  # DVI has no sound
    if mode:
        lines.append(f"Sound source {cables.sound_name(mode)}")
    if port == 5:
        status = wire.get("converter_status") or {}
        if status.get("status_read"):
            lines.append("Status read" if status["valid"] else "Invalid status")
            if status["khz"]:
                lines.append(f'Sound clock  {status["khz"]} kHz')
        else:
            lines.append("Awaiting status read")
    else:
        avi = report.get("avi") or {}
        lines.append("AVI valid" if avi.get("valid") else "AVI not sent" if form == sx7a_format.DVI
                     else "AVI unconfirmed")
        if form in sx7a_format.HDR:
            lines.append(f'HDR InfoFrame {"read" if report.get("hdr_read") else "not read yet"}')
        audio = wire.get("audio")
        if audio and audio["port"] == port:
            depth = f'PCM · {audio["depth"]} bit' if audio["depth"] else "Compressed"
            lines.append(f'Sound clock  {audio["rate"] / 1000:g} kHz · {depth}')
            missing = [label for key, label in pcm.RECEIVER_READS if not audio[key]]
            if not audio["valid"]:
                lines.append("Invalid sound report")
            if missing:
                lines.append("Awaiting " + ", ".join(missing))
            elif audio["valid"]:
                lines.append("Audio data read")
            if "frames" in audio:
                lines.append(f'Input clock  {audio["frames"]:,} frames')
        elif mode:
            lines.append("Awaiting sound report")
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
    if gpu.get("blits") or gpu.get("blit_rejections"):
        lines.extend([f'2D completed   {gpu["blits"]}', f'2D rejected    {gpu["blit_rejections"]}'])
    if gpu.get("gpu_write_bytes") or gpu.get("blit_bytes"):
        lines.extend([f'GPU writes     {gpu["gpu_write_bytes"]:,} B',
                      f'2D traffic     {gpu["blit_bytes"]:,} B estimated'])
    if gpu.get("gpu_jobs"):
        lines.extend(["", "Time on the TV, estimated",
                      f'Jobs           {gpu["gpu_jobs"]:,}',
                      f'Total          {gpu["gpu_ns"] / 1e9:,.3f} s',
                      f'Longest        {gpu["gpu_longest_ns"] / 1e6:.2f} ms'])
        if gpu["gpu_late"]:
            # The computer drew them too slowly. The TV would have been in time.
            lines.append(f'Late here      {gpu["gpu_late"]:,}, up to {gpu["gpu_late_ns"] / 1e6:,.0f} ms')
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
        if io.read_ns is not None and io.write_ns is not None:
            lines.extend([f"Host read time {io.read_ns / 1e9:,.3f} s",
                          f"Host write time {io.write_ns / 1e9:,.3f} s"])
    lines.append("USB · read only · last sample")
    for i, (kind, reads) in enumerate(zip(usb, data["usb_reads"], strict=True), 1):
        if kind == "bolt":
            lines.append(f"USB {i}  Virtual Bolt receiver")
            continue
        lines.append(f"USB {i}  " + ("Disconnected" if kind == "empty" else f"{kind} · {reads:,} reads"))
        if kind != "empty" and "usb_stats" in data:
            stats = data["usb_stats"][i - 1]
            if stats is None:
                lines[-1] = f"USB {i}  {kind} · awaiting counters"
            else:
                lines.append(f"  {stats.bytes_read:,} bytes · read errors {stats.errors:,}")
        if (reports := data.get("usb_transfers")) and (received := reports[i - 1]):
            labels = ("Payload", "Selector") if kind == "update" else ("Chart", "Text")
            lines.extend([f"  This insertion · {received.commands:,} read commands",
                          f"  MBR {received.mbr:,} B · root {received.directory:,} B",
                          f"  {labels[0]} {received.first:,} B · prefix {received.first_prefix:,} B",
                          f"  {labels[1]} {received.second:,} B · prefix {received.second_prefix:,} B"])
            if received.unique is not None:
                first, second = received.unique
                lines.extend([f"  Distinct {labels[0].lower()} bytes {first:,}",
                              f"  Distinct {labels[1].lower()} bytes {second:,}"])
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


def _limits(data):
    """Record the virtual plugs separately from unsupported signal paths."""
    bench = "test" in data
    lines = ["Cable state only"]
    for name, label in cables.passive_plugs(data["sockets"]["cables"]):
        if bench or name != cables.SOCKETS[cables.OPTICAL].name:
            lines.extend([name, f'  {label or "Disconnected"}'])
    lines.extend(["", "Signal limits", "HDMI charts use 8-bit SDR"])
    if bench:
        lines.extend(["No analog or optical stream", "No stock speaker output"])
    else:
        lines.extend(["No analog stream", "SRS effects are approximated",
                      "", "Outside boot verification", "Transport demultiplexing",
                      "Converter flash programming", "DRM and secure-world behavior",
                      "Recovery on a physical TV"])
    return lines


def describe(topic, data, usb, *, stopped_divisor=None):
    if topic == "limits":
        return _limits(data)
    if topic == "controller":
        return _controller(data, stopped_divisor is not None)
    if topic == "storage":
        return _storage(data, usb)
    if topic == "startup":
        return _startup(data, stopped_divisor)
    if topic == "display":
        lines = _display(data["timing"])
        for history in data.get("latches", ()):
            if summary := sx7a_latches.lines(history):
                lines.extend(["", *summary])
        return lines
    if topic == "arm":
        return core_speed.describe(data.get("cores")) + _arm(data["arm_interrupts"], data["timing"].ms / 1000)
    if topic == "media":
        return _media(data["media"], data.get("decoder"))
    if topic == "panel":
        if data.get("standby"):
            return ["Standby · panel off"]
        return _panel(data["panel"], data["sockets"], data.get("plane_controls"),
                      data.get("gate_activity"), data.get("backlight"), data.get("scaler_unset"),
                      data.get("panel_power"), data.get("power_cut", False), data.get("colors"),
                      data.get("color_format"), data.get("converter_line"),
                      data.get("layer_factor", 1))
    if topic == "capture":
        return _capture(data)
    if topic == "amp":
        if data.get("standby"):
            return ["Standby · amplifier off"]
        return _amplifier(data["sockets"]["amplifier"])
    if topic == "sound":
        if data.get("standby"):
            return ["Standby · no sound"]
        return sound_path.lines(data.get("sound"))
    if topic == "optical":
        if data.get("standby"):
            return ["Standby · no optical signal"]
        return optical.lines(data.get("optical"), data["sockets"]["cables"]["devices"][cables.OPTICAL])
    if topic == "memory":
        lines = sx7a_pman.describe(data.get("guard"), data.get("uncached")) + [""] + sx7a_ledger.describe(data.get("ledger"))
        if data.get("readback"):
            lines += [""] + readback.describe(data["readback"])
        if warnings := data.get("warnings"):
            lines += ["", "Warnings of the engines"]
            lines += [f"{count:,} × {name} · {text}" for (name, text), count in warnings.items()]
        return lines
    if topic == "gpu":
        return _graphics(data["graphics"])
    if topic == "i2c":
        return _devices(data)
    if topic == "network":
        return _network(data.get("network"))
    if topic == "cec":
        return cec_lines(data["sockets"]["cables"].get("cec"))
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
            if usb[i] == "bolt":
                lines.append(f"USB {i+1}       Virtual Bolt receiver")
            elif usb[i] != "empty":
                lines.append(f"USB {i+1}       {count} reads")
        if gpu["rejected"]:
            lines.append(f'Rejected    {sum(gpu["rejected"].values())} · Graphics')
        if gpu.get("blit_rejections"):
            lines.append(f'2D refused  {gpu["blit_rejections"]} · Graphics')
        if stopped := sx7a_pman.short(data.get("guard")):
            lines.append(stopped)
        lines.extend(sx7a_ledger.summary(data.get("ledger")))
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
