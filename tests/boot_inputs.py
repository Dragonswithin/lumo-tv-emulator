# SPDX-License-Identifier: GPL-2.0-or-later
"""HDMI checks for the generated boot card, run by `tests.boot_check --hdmi`.

`check_receivers` drives the real port controls and infrared keys of an
open window. It compares the pictures, layers, audio formats and display
clocks with both the guest's reports in RAM and the device models' own
counters. The caller owns the board and the window and supplies helpers
that wait for a condition, read a pixel, press a key and check the volume.

A report that a device model or the guest is writing at that moment reads
as missing. Checks therefore use the sample that `wait` returns and do not
read a second one.
"""
import os
import struct
from unittest import mock

from sim import board_counters, light, machine, pcm, sx7_controller as controller, sx7a_cables as cables
from sim import sx7a_hdcp, sx7a_mixer, sx7a_signals as signals, sx7a_timing as timing, sx7a_window, sx7b_display as planes


def check_video_stamps(first, last, hz):
    # A late poll can span several whole frames and the 32-bit wrap.
    # The display engine rounds to ns and truncates to 400 MHz ticks.
    ticks = (last - first) & 0xffffffff
    periods = round(ticks * hz / 400_000_000)
    assert periods and abs(ticks - periods * 400_000_000 / hz) <= 2, (first, last, hz)


def check_receivers(board, window, wait, pixel, check_volume, press):
    """Use the port controls and IR. Check both guest RAM and independent hardware counters."""
    from PySide6.QtTest import QTest

    controls = window.inputs
    window.show_ports.setChecked(True)
    controls.sections.button(1).click()
    controls.topic.setCurrentIndex(controls.topic.findData("capture"))

    def wire():
        return board.observe()["sockets"]["cables"]

    def packet():
        return os.pread(board.ram, 62, 0x10050)

    def select(port):
        before = board.remote.transmitted
        controls.route.click()
        wait(lambda: board.remote.transmitted == before + 1, f"HDMI {port + 1} infrared key")
        assert controller.HEADER.unpack(os.pread(board.link, controller.HEADER.size, 0))[-1][3] == 0x81 + port

    def picture(port, signal):
        assert os.pread(board.ram, 4, 0x10090) == bytes(4), "I²C transfer error"
        pixels = board.monitor.read(port, signal.word)
        assert signals.pattern_sampling(pixels, signal.mode) == signal.sampling
        assert window.panel.pattern.width() == signal.mode.image_width
        assert window.panel.pattern.height() == signal.mode.height
        # The diamond is on the main chip's plane 1, which does not reach the panel while the converter shows HDMI 5.
        wait(lambda: (pixel(.5, .5) == "#ff8000") == (port != 4), f"startup layer over HDMI {port + 1}")
        assert pixel(.1, .25) == "#bfbfbf"

    def ready(port, mode):
        """Return the cable report once this input's receiver has read everything."""
        data = wire()
        rx, sound = data.get("receiver", {}), data.get("audio", {})
        return (rx.get("port") == port + 1 and rx["sampled"] and rx.get("avi")
                and rx.get("cadence", {}).get("ack", 0) >= 2
                and sound.get("mode") == mode and sound.get("clock_read")
                and packet()[4:6] == bytes([10, cables.SWITCH[port]]) and data)

    def keeps_lock(port, mode, edges):
        """Compare the edges counted since the lock. A new lock starts from zero."""
        now = wait(lambda: ready(port, mode), f"HDMI {port + 1} reports")["receiver"]["cadence"]["edges"]
        assert now >= edges, f"HDMI {port + 1} locked again"
        return now

    def check_av(port, mode):
        loop = wait(lambda: pcm.read_av(board.ram, port + 1, mode), f"AV mailbox HDMI {port+1} mode {mode}")
        assert loop.samples == pcm.reference(port + 1, mode).samples
        wait(lambda: (again := pcm.read_av(board.ram, port + 1, mode)) and again.interrupts > loop.interrupts,
             "AV IRQ acknowledgment and next request")
        # The handler updates the frame count before the block count.
        # Retry when the sample straddles those two stores.
        def paced():
            nonlocal blocks
            blocks, frames = struct.unpack("<2I", os.pread(board.ram, 8, pcm.REPORT + 16))
            return blocks >= 2 and frames == blocks * (loop.rate // 100)

        blocks = 0
        wait(paced, "AV sample timer")
        stats = board_counters.media_activity(board.video)["av"]
        assert stats.timers >= stats.timer_clears >= blocks and stats.raises
        assert stats.reads >= stats.clears >= loop.interrupts

    wait(lambda: wire().get("ddc") == [True] * 4 and all(wire()["profiles"][:4]), "C52 EDID publication")
    assert all(wire()["hpd"]) and all(p["stereo"] == 511 for p in wire()["profiles"][:4])
    controls.plug.setCurrentIndex(1)
    wait(lambda: wire()["sense"][0], "5 V sense")
    assert not any(wire()["clock"]) and not packet()[4]
    cases = ((signals.Signal(signals.TIMINGS[16]), 9),
             (signals.Signal(signals.TIMINGS[4], alternate=True), 5),
             (signals.Signal(signals.TIMINGS[5], color=1), 1),
             (signals.Signal(signals.TIMINGS[97], color=3), 8))
    for port, (signal, mode) in enumerate(cases):
        controls.port.setCurrentIndex(port)
        source = controls.source(port)
        source.select(signal.word)
        source.audio.setCurrentIndex(source.audio.findData(mode))
        source.audio.activated.emit(source.audio.currentIndex())
        controls.plug.setCurrentIndex(2)
        if port == 0:
            wait(lambda: ready(port, mode), "receiver before selection")
            assert not wire().get("active") and window.current is None
            wait(lambda: "HDMI 1 timing read" in controls.history.toPlainText(), "timing before selection")
            assert "HDMI 1 active" not in controls.history.toPlainText()
        select(port)
        wait(lambda: ready(port, mode), f"HDMI {port + 1} guest capture")
        wait(lambda: window.current == (port + 1, signal.word), "converter output")
        read = packet()
        data = wait(lambda: ready(port, mode), f"HDMI {port + 1} reports")
        rx, sound = data["receiver"], data["audio"]
        assert data["switch"] == port + 1 and signal.matches_avi(rx["avi"]), rx
        assert data["active"] == port + 1 and data["route"] == "main"
        if port == 0:
            # The guest never sets up the scaler. Its picture stays black until this test marks it as set up.
            assert window.scaler_unset()
            wait(lambda: pixel(.1, .25) == "#000000", "no picture without a scaler")
            for bank in (0, sx7a_window.FIRST_BANK):
                os.pwrite(board.bus, b"\1", sx7a_window.CROP - bank)
            wait(lambda: pixel(.1, .25) != "#000000", "picture with the scaler")
            # The converter can leave out the graphics. This guest never asks for that.
            seen, off = pixel(.5, .5), board_counters.ConverterOSD(False, 0, 1, 0, 0, None, 0, 0)
            with mock.patch.object(board_counters, "converter_osd", return_value=off):
                wait(lambda: pixel(.5, .5) != seen, "picture without the graphics")
            wait(lambda: pixel(.5, .5) == seen, "graphics back")
            # This guest never loads the receiver's keys, so a source with HDCP keeps its picture back.
            window.inputs.set_hdcp(port, 1)
            wait(lambda: pixel(.1, .25) == "#000000" and wire()["hdcp"][port][1] == sx7a_hdcp.FAILED, "HDCP refusal")
            window.inputs.set_hdcp(port, 0)
            wait(lambda: pixel(.1, .25) != "#000000", "picture without HDCP")
        picture(port, signal)
        assert abs(rx["cadence"]["hz"] - float(signal.hz)) < .001, rx
        stamp = machine.read32(board.ram, 0x10230)
        wait(lambda: machine.read32(board.ram, 0x10230) != stamp, "MIPS capture timestamp")
        # The receiver rounds the source pixel clock to the nearest Hz.
        rate = signal.hz * round(signal.pixels) / signal.pixels
        check_video_stamps(stamp, machine.read32(board.ram, 0x10230), rate)
        assert read[4:6] == bytes([10, cables.SWITCH[port]]) and int.from_bytes(read[:4], "little")
        count = int.from_bytes(read[8:12], "little")
        assert abs(count - 6553600000000 / signal.tmds) <= 1, count
        width, height = signal.mode.total
        shift = int(signal.color == 3)
        assert struct.unpack_from(">4H", read, 12) == (
            width >> shift, height, signal.mode.width >> shift, signal.mode.height)
        avi, audio = read[20:37], read[40:54]
        assert avi[:3] == b"\x82\x02\x0d" and not sum(avi) % 256
        assert avi[4] >> 5 & 3 == signal.color and avi[7] == signal.mode.code
        assert audio[:3] == b"\x84\x01\x0a" and not sum(audio) % 256
        assert sound["valid"] and all(sound[k] for k in ("packet_read", "clock_read", "rate_read", "detector_read"))
        assert int.from_bytes(read[54:57], "little") == sound["n"]
        assert int.from_bytes(read[57:60], "little") == sound["cts"]
        assert read[61] >> 4 == 1 + (mode - 1) // 3
        check_av(port, mode)
        wait(lambda: "Audio data read" in controls.probes.text(), "capture observation")
        print(f"PASS  HDMI {port+1}  {signal.mode.resolution}  {signal.rate}  {signal.sampling}  "
              f'{sound["rate"]} Hz {sound["depth"]}-bit PCM', flush=True)
        if port == 0:
            log = controls.history.toPlainText()
            assert log.count("HDMI 1 timing read") == 1 and "HDMI 1 active" in log
            window.native.click()
            wait(lambda: "Source pixels" in window.status.text(), "native source inspection")
            assert window.panel.native and pixel(.5, .5) != "#ff8000"
            window.native.click()
            wait(lambda: "Startup layer" in window.status.text(), "composed picture")
            assert pixel(.5, .5) == "#ff8000"
            source.audio.setCurrentIndex(0)
            source.audio.activated.emit(0)
            wait(lambda: not wire().get("audio") and not machine.read32(board.ram, pcm.REPORT),
                 "PCM stopped while the picture stayed active")
            assert window.current == (1, signal.word)
            before = board_counters.media_activity(board.video)["av"].timers
            QTest.qWait(100)
            assert board_counters.media_activity(board.video)["av"].timers == before
            for setting in range(1, 10):
                source.audio.setCurrentIndex(source.audio.findData(setting))
                source.audio.activated.emit(source.audio.currentIndex())
                wait(lambda: ready(port, setting), "HDMI 1 PCM retune")
                check_av(port, setting)
            print("PASS  AV mailbox IRQ and stereo samples at all nine PCM settings", flush=True)
        controls.plug.setCurrentIndex(0)
        wait(lambda: wire()["released"][port] and not packet()[4] and window.current is None, "unplug and release")
        wait(lambda: not machine.read32(board.ram, pcm.REPORT), "AV cleared the old PCM format")
        assert window.panel.pattern.isNull() and pixel(.1, .25) == "#000000"
        assert not {"receiver", "audio", "active"} & wire().keys()

    # HDMI 5 has its own converter, timing format, EDID and status.
    controls.port.setCurrentIndex(4)
    source = controls.source(4)
    source.audio.setCurrentIndex(source.audio.findData(7))
    source.audio.activated.emit(source.audio.currentIndex())
    samples = light.light_status(board.video)["samples"]
    for signal in (signals.Signal(signals.TIMINGS[63]), signals.Signal(signals.TIMINGS[97], color=3)):
        source.select(signal.word)
        if controls.plug.currentData() == 2:
            source.changed.emit()  # retune the same cable without pressing the IR key again
        else:
            controls.plug.setCurrentIndex(2)
            select(4)
        wait(lambda: window.current == (5, signal.word) and
             wire().get("converter_status", {}).get("status_read"), "HDMI 5 converter read")
        picture(4, signal)
        data = wire()
        assert data["route"] == "converter" and data["active"] == 5 and data["profiles"][4]
        assert data["converter_status"]["valid"] and data["converter_status"]["khz"] == 48
        assert abs(data["cadence"]["hz"] - float(signal.hz)) < .001
        converter_timing = os.pread(board.ram, 17, 0x100a0)
        status = os.pread(board.ram, 14, 0x100b4)
        assert converter_timing[:4] == bytes([254, 6, 13, 0]) and status[:4] == bytes([254, 7, 10, 0])
        assert struct.unpack_from("<HHBB", converter_timing, 7) == (
            signal.mode.width, signal.mode.height, 1, round(signal.hz)), converter_timing
        assert status[4:7] == bytes([1, 1, 48]) and status[10] == (5 if signal.color == 3 else 1)
        print(f"PASS  HDMI 5  {signal.mode.resolution}  {signal.rate}  {signal.sampling}  converter status", flush=True)
    wait(lambda: "Sound clock  48 kHz" in controls.probes.text(), "converter indication")
    check_volume()
    assert window.current == (5, signal.word)
    raw = light.light_status(board.video)
    assert raw["samples"] > samples and raw["measured"] == 0xabc and not raw["rejected"], raw
    assert not board_counters.missing_starts(board.video)

    # Connecting a second cable cannot replace the selected picture.
    controls.port.setCurrentIndex(0)
    controls.plug.setCurrentIndex(2)
    edges = keeps_lock(0, 9, 0)
    assert window.current == (5, signal.word) and wire()["active"] == 5
    wait(lambda: "HDMI 1 · Receiver" in controls.probes.text(), "both HDMI reports")
    reports = controls.probes.text()
    assert reports.startswith("HDMI 5 · Converter\nRouted to panel") and "Sampled · no panel route" in reports
    assert "Sound clock  48 kHz" in reports and "Sound clock  48 kHz · PCM · 24 bit" in reports
    # The ARM guest has a whole-kHz status byte, independent of the main
    # receiver. A silent HDMI 5 must also silence the AV mailbox when HDMI
    # 1 has audio. The diagnostic never claims to read a source bit depth.
    controls.port.setCurrentIndex(4)
    assert controls.stereo.isHidden()  # The local-card launcher cannot play guest samples.
    for setting in (0, 1, 2, 3, 4, 5, 6, 8, 9, 7):
        source.audio.setCurrentIndex(source.audio.findData(setting))
        source.audio.activated.emit(source.audio.currentIndex())
        wait(lambda: (status := wire().get("converter_status")) and status["valid"]
             and status["mode"] == setting and status["status_read"], "HDMI 5 status retune")
        if not setting:
            wait(lambda: not machine.read32(board.ram, pcm.REPORT), "silent HDMI 5")
            assert pcm.observe(wire(), board.ram) is None
        else:
            expected = 1 + 3 * ((setting - 1) // 3)
            check_av(4, expected)
            loop = wait(lambda: pcm.observe(wire(), board.ram), "HDMI 5 test samples")
            assert (loop.port, loop.mode) == (5, expected)
        assert window.current == (5, signal.word)
        edges = keeps_lock(0, 9, edges)
    controls.plug.setCurrentIndex(0)
    wait(lambda: wire()["released"][4] and not machine.read32(board.ram, pcm.REPORT),
         "HDMI 5 unplug stops AV while HDMI 1 stays connected")
    assert window.current is None
    keeps_lock(0, 9, edges)
    controls.plug.setCurrentIndex(2)
    wait(lambda: window.current == (5, signal.word), "reconnected HDMI 5")
    check_av(4, 7)
    print("PASS  HDMI 5 rates, 16-bit test samples and silence with HDMI 1 still locked", flush=True)

    # Only this generated card gives Menu, Info and Exit these meanings.
    # The ARM draws into one latched surface. Verify pixels, control words
    # and the desktop's stable two-capture reports independently. Over HDMI 5
    # the page stays unseen whatever its gate says.
    def overlay(port, kind, hidden):
        gate = "off" if hidden else "on"
        unseen = hidden or port == 5
        def ready():
            entries = [s for s in controls.history.toPlainText().splitlines() if " · overlay flips " in s]
            return (entries and f"HDMI {port} · Primary clear · {kind} ·" in entries[-1]
                    and f" · gate {gate} ·" in entries[-1] and window.overlay_hidden == unseen)

        wait(ready, f"HDMI {port} · {kind} · gate {gate}")
        state = board.observe()
        assert state["sockets"]["cables"]["active"] == port
        planes_on = state["plane_controls"]
        assert not planes_on.direct and planes_on.overlay[:2] == (not hidden, not hidden)
        assert pixel(.1, .25) == ("#000000" if kind == "Black overlay" and not unseen else "#bfbfbf")
        return planes.switches(board.video), os.pread(board.video, 4, planes.SX7A_LATCHED_OVERLAY)

    press("menu", b"\x04\xfb\x4f\xb0")
    latched = overlay(5, "Black overlay", False)
    assert latched[0][1] & 3 == 1 and any(latched[1])
    opaque = window.last[1]
    press("info", b"\x04\xfb\x1b\xe4")
    assert latched == overlay(5, "Overlay clear", False)
    assert window.last[1] != opaque
    press("menu", b"\x04\xfb\x4f\xb0")
    assert latched == overlay(5, "Black overlay", False)
    press("exit", b"\x04\xfb\x49\xb6")
    assert latched == overlay(5, "Black overlay", True)
    assert window.last[1] == opaque
    # A viewer starting here has missed all earlier overlay enables.
    # The two primary gates and the latched primary are still present.
    fresh = sx7a_mixer.Visibility()
    captured = fresh.capture(board, None)
    assert captured and captured[1] and not fresh.enabled_seen and captured[0] == window.last
    controls.port.setCurrentIndex(0)
    select(0)
    wait(lambda: window.current == (1, signals.DEFAULT), "IR switch while both inputs are active")
    check_av(0, 9)
    reports = controls.probes.text()
    assert reports.startswith("HDMI 1 · Receiver\nRouted to panel") and "HDMI 5 · Converter" in reports
    assert reports.count("Routed to panel") == 1
    assert latched == overlay(1, "Black overlay", True)
    # A closed black page stays latched while the source advances.
    lock = window.publication[:2]
    still = window.panel.pattern.copy()
    controls.plug.setCurrentIndex(controls.plug.findText("Moving pattern"))
    wait(lambda: window.publication and window.publication[3] and window.panel.pattern != still,
         "moving chart behind the hidden overlay")
    first = window.publication[3]
    wait(lambda: window.publication and window.publication[3] > first, "later receiver picture")
    assert window.publication[:2] == lock and window.last[1] == opaque and window.overlay_hidden
    controls.plug.setCurrentIndex(controls.plug.findText("Test pattern"))
    wait(lambda: window.publication and not window.publication[3] and window.panel.pattern == still,
         "restore the static chart on the same lock")
    assert window.publication[:2] == lock and latched == overlay(1, "Black overlay", True)
    print("PASS  Moving HDMI 1 frames beneath a closed black page at a fixed address", flush=True)
    controls.port.setCurrentIndex(4)
    select(4)
    assert latched == overlay(5, "Black overlay", True)
    press("menu", b"\x04\xfb\x4f\xb0")
    assert latched == overlay(5, "Black overlay", False)
    # The same open page covers HDMI 1, which passes the main chip.
    controls.port.setCurrentIndex(0)
    select(0)
    assert latched == overlay(1, "Black overlay", False)
    controls.port.setCurrentIndex(4)
    select(4)
    assert latched == overlay(5, "Black overlay", False)
    press("exit", b"\x04\xfb\x49\xb6")
    assert latched == overlay(5, "Black overlay", True)
    gates = board.observe()["gate_activity"]["ARM"]
    assert gates.full_on == gates.full_off == 2 and window.last[1] == opaque, gates
    print("PASS  A black page covers HDMI 1 and never HDMI 5, open, cleared or closed", flush=True)
    controls.port.setCurrentIndex(0)
    select(0)
    wait(lambda: window.current == (1, signals.DEFAULT), "return to main receiver")
    controls.port.setCurrentIndex(4)
    controls.plug.setCurrentIndex(0)
    wait(lambda: wire()["released"][4], "converter unplug")
    assert window.current == (1, signals.DEFAULT)
    wait(lambda: "HDMI 5" not in controls.probes.text(), "unplugged converter report removed")
    controls.port.setCurrentIndex(0)
    for _ in range(3):
        generation = os.pread(board.ram, 1, 0x1004e)
        controls.plug.setCurrentIndex(1)
        wait(lambda: window.current is None and not wire()["clock"][0] and not packet()[4]
             and not machine.read32(board.ram, 0x1004c) & 0xff00, "loss of clock with cable powered")
        assert wire()["sense"][0]
        controls.plug.setCurrentIndex(2)
        wait(lambda: window.current == (1, signals.DEFAULT), "reacquisition without a second IR command")
        assert os.pread(board.ram, 1, 0x1004e) != generation
    _, _, malformed, _, received, rejected, untracked = struct.unpack("<7I", os.pread(board.video, 28, 0x3000))
    assert received >= 62 and not (malformed or rejected or untracked)
    print("PASS  Simultaneous locks, IR switch, 5 V without clock and recovery", flush=True)

    # The generated MIPS guest programs totals from the AVI code or
    # the two PC totals, then samples both line counts on interrupt 27.
    def scan():
        return struct.unpack("<4I", os.pread(board.ram, 16, 0x10234))

    def retune(word):
        controls.plug.setCurrentIndex(1)
        wait(lambda: window.current is None and not packet()[4], "release before timing change")
        controls.source(0).select(word)
        controls.plug.setCurrentIndex(2)
        wait(lambda: window.current == (1, word), "main receiver timing change")

    def check_scan(code, rows, lines, counts, columns=2208, clock=148_500_000):
        mode = signals.TIMINGS[code]
        word = signals.Signal(mode).word
        retune(word)
        proc_hz = 309_000_000 / (2200 * rows)
        panel_hz = clock / (columns * lines)

        def synced():
            proc_out, panel_in, *measured = scan()
            return (proc_out == panel_in != 0 and tuple(measured) == counts and
                    timing.read(board.video).panel.panel_millihz == round(panel_hz * 1000))

        wait(synced, f"{mode.name} line counts and shared processor output / panel input edge")
        assert timing.read(board.video).panel.processor_millihz == round(proc_hz * 1000)
        before = scan()[0]
        output = machine.read32(board.ram, 0x10044)
        wait(lambda: scan()[0] != before and machine.read32(board.ram, 0x10044) != output,
             f"{mode.name} processor and panel interrupts")
        check_video_stamps(before, scan()[0], proc_hz)
        check_video_stamps(output, machine.read32(board.ram, 0x10044), panel_hz)
        return word

    # IRQ 116 carries the menu layer's raster and the picture's, which runs
    # at the panel's rate. Each must keep its own rate, and the guest must
    # clear every one of them.
    def mixer_rates(hz):
        start = timing.read(board.video)
        now = wait(lambda: (r := timing.read(board.video)).raised[3] >= start.raised[3] + 96 and r,
                   "96 frames of the picture mixer")
        seconds = (now.ms - start.ms) / 1000
        # A late host callback merges frames, and a late guest finds a
        # source still pending from the frame before.
        missed, pending = now.skipped - start.skipped, now.pending - start.pending
        for source, rate in zip((2, 3), hz, strict=True):
            frames = now.raised[source] - start.raised[source]
            clears = now.cleared[source] - start.cleared[source]
            assert -5 - 2 * missed < frames - rate * seconds < 2, (source, frames, seconds, start, now)
            assert -1 <= frames - clears <= 1 + pending, (source, start, now)
        return now

    # DMT modes share AVI code zero. VICs 1 and 2 have different clocks but
    # the same rate, and so the same line counts.
    check_scan(137, 2329, 1115, (2328, 1115))
    check_scan(144, 2341, 1121, (2340, 1120))
    check_scan(1, 2344, 1122, (2343, 1122))
    print("PASS  800 × 600, 1024 × 768 and 640 × 480 processor and panel clocks", flush=True)
    check_scan(2, 2344, 1122, (2343, 1122))
    check_scan(18, 2809, 1345, (2809, 1345))
    print("PASS  480p59.94 and widescreen 576p50 processor and panel clocks", flush=True)
    check_scan(97, 2341, 2250, (2340, 2250), 4400, 594_000_000)
    check_scan(63, 1171, 1121, (1170, 1121), clock=297_000_000)
    mixer_rates((119.993, 119.993))
    print("PASS  2160p60 and 1080p120 processor and panel clocks and mixer interrupts at 120 Hz", flush=True)
    film = check_scan(32, 5852, 1401, (5852, 2802))

    # The Info key gives the menu layer a raster of its own.
    clock = mixer_rates((48.005, 48.005))
    assert (clock.picture_millihz, clock.menu_millihz) == (48005, 0), clock
    press("info", b"\x04\xfb\x1b\xe4")
    wait(lambda: timing.read(board.video).menu_millihz == 59947, "raster of the menu layer")
    pulses = clock.pulses
    clock = mixer_rates((59.947, 48.005))
    assert clock.picture_millihz == 48005 and clock.pulses - pulses > 2 * 96, clock
    press("exit", b"\x04\xfb\x49\xb6")
    wait(lambda: not timing.read(board.video).menu_millihz, "menu layer on the picture's frames")
    mixer_rates((48.005, 48.005))
    print("PASS  Mixer interrupts at 48 Hz for the film and 59.947 Hz for the menu layer", flush=True)

    # Keep the 24 Hz capture running while the converter shows 50 Hz. That
    # picture joins behind the two rasters. This guest leaves them as they
    # are on HDMI 5, so neither they nor the line counts may change.
    aux = signals.Signal(signals.TIMINGS[31]).word
    controls.port.setCurrentIndex(4)
    controls.source(4).select(aux)
    controls.plug.setCurrentIndex(2)
    select(4)
    wait(lambda: window.current == (5, aux) and wire()["clock"][0], "HDMI 5 with film in the background")
    output, start = machine.read32(board.ram, 0x10044), timing.read(board.video).panel
    now = wait(lambda: (r := timing.read(board.video).panel).boundaries >= start.boundaries + 96 and r,
               "96 panel frames on HDMI 5")
    check_video_stamps(output, machine.read32(board.ram, 0x10044), 148_500_000 / (2208 * 1401))
    assert now.panel_millihz == 48005 and scan()[2:] == (5852, 2802), (start, now, scan())
    controls.port.setCurrentIndex(0)
    select(0)
    wait(lambda: window.current == (1, film) and scan()[2:] == (5852, 2802)
         and timing.read(board.video).panel.panel_millihz == 48005, "film from HDMI 5")
    controls.port.setCurrentIndex(4)
    controls.plug.setCurrentIndex(0)
    wait(lambda: wire()["released"][4], "release converter after timing comparison")
    controls.port.setCurrentIndex(0)
    print("PASS  Processor and panel clocks unchanged by the picture on HDMI 5", flush=True)
    retune(signals.DEFAULT)
    wait(lambda: timing.read(board.video).panel.panel_millihz == 60000, "shared clock restored")
    print("PASS  MIPS IRQ 27 processor timestamps, line counts and 24 to 48 Hz scanout", flush=True)
