# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the public CPU launcher with a tiny, locally assembled test card."""
import argparse
import contextlib
import gzip
import hashlib
import os
from pathlib import Path
import shutil
import struct
import tempfile
import time
import zipfile

from sim import board_monitor, demo, light, machine, profile, qmp, sx7_controller as controller, sx7a_cables as cables, usb
from sim import sx7a_keypad as keys, sx7a_timing as timing, sx7b_display as planes
from sim import network, pcm, sx7a_remote as ir, sx7a_signals as signals


def counter(boots):
    return demo.COUNTER.pack(b"LUMOBOOT", boots, boots ^ 0xffffffff)


def transfers_complete(board):
    io = board.card_io
    return io and io.reads >= demo.PAYLOAD // 512 + 2 and io.writes


def check_storage(board, boots):
    stage, ocr, resumes, count, error, command = struct.unpack("<6I", os.pread(board.ram, 24, 0x10100))
    assert stage == 6 and not error and command >> 24 == 17
    assert ocr >> 30 == 3 and resumes == demo.PAYLOAD // 4096 - 1
    assert os.pread(board.ram, demo.PAYLOAD, demo.ADDRESS) == os.pread(board.card, demo.PAYLOAD, demo.HANDOFF)
    assert count == boots and os.pread(board.card, demo.COUNTER.size, demo.COUNTER_OFFSET) == counter(boots)
    io = board.card_io
    assert io and (io.reads, io.writes) == (demo.PAYLOAD // 512 + 2, 1), (
        "Rebuild the engines for eMMC accounting", io)
    assert io.read_bytes == demo.PAYLOAD + 1024 and io.written_bytes == 512
    assert not (io.read_errors or io.write_errors)
    print(f"PASS  eMMC boot0 SDMA, {resumes} boundary resumes, user block verified · boot {boots}", flush=True)


def check_saved(path, programs):
    """Start new processors on a fresh copy of the exported disk."""
    with contextlib.ExitStack() as stack:
        guest = machine.Machine(stack, path, programs=programs)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            guest.poll()
            if guest.display and transfers_complete(guest):
                break
            time.sleep(.01)
        assert guest.display
        check_storage(guest, 2)
    with path.open("rb") as saved:
        saved.seek(demo.COUNTER_OFFSET)
        assert saved.read(demo.COUNTER.size) == counter(1)
    print("PASS  Cold boot from saved card retained the previous write and preserved the saved file", flush=True)


def check_loader_rejection(path, programs):
    """Damage the generated second stage or record. Neither may allow a write."""
    for offset, step in ((demo.HANDOFF + demo.PAYLOAD - 1, 3),
                         (demo.COUNTER_OFFSET, 4), (demo.COUNTER_OFFSET + 15, 4)):
        with path.open("r+b", buffering=0) as source:
            old = os.pread(source.fileno(), 1, offset)
            os.pwrite(source.fileno(), bytes([old[0] ^ 1]), offset)
            try:
                with contextlib.ExitStack() as stack:
                    guest = machine.Machine(stack, path, programs=programs)
                    deadline = time.monotonic() + 5
                    while time.monotonic() < deadline and not machine.read32(guest.ram, 0x10100) >> 31:
                        guest.poll()
                        time.sleep(.01)
                    assert machine.read32(guest.ram, 0x10100) == 0x80000000 | step
                    io = qmp.CardIO.sample(guest.clocks["arm"].request("query-blockstats"))
                    assert io.reads == demo.PAYLOAD // 512 + (step == 4) and not io.writes, io
                    assert not (io.write_errors or io.read_errors) and set(guest.tasks) == {"arm"}
                    for start in (0, demo.COUNTER_OFFSET):
                        size = demo.HANDOFF + demo.PAYLOAD if start == 0 else 512
                        assert os.pread(guest.card, size, start) == os.pread(source.fileno(), size, start)
            finally:
                os.pwrite(source.fileno(), old, offset)
    print("PASS  Rejected damaged payload, record label and count before writes", flush=True)


def check_radio(board):
    """Decode the EHCI1 data returned to the ARM, independently of PORTSC."""
    address = 0x12000
    stage = machine.read32(board.ram, address)
    assert stage == 0x600d, f"EHCI1 radio stopped at transfer {stage}"
    device = os.pread(board.ram, 18, address + 64)
    assert device[:2] == b"\x12\x01" and device[7] == 64 and device[17] == 1, device
    assert struct.unpack_from("<HH", device, 8) == (0x0a5c, 0x0bdc), device
    header = os.pread(board.ram, 9, address + 96)
    size = int.from_bytes(header[2:4], "little")
    assert 9 <= size <= 512 and header[4:6] == bytes([3, 1]), header
    tree = os.pread(board.ram, size, address + 128)
    assert tree[:9] == header
    interfaces = {}
    endpoints = None
    offset = 0
    while offset < size:
        length, kind = tree[offset:offset+2]
        assert length >= 2 and length <= size - offset
        item = tree[offset:offset+length]
        if kind == 4:  # Interface and alternate setting
            key = tuple(item[2:4])
            assert length == 9 and key not in interfaces
            endpoints = {}
            interfaces[key] = (item[5], item[4], endpoints)
        elif kind == 5:  # Endpoint address, transfer type and packet size
            assert length >= 7 and endpoints is not None and item[2] not in endpoints
            endpoints[item[2]] = (item[3] & 3, int.from_bytes(item[4:6], "little"))
        offset += length
    assert interfaces[0, 0] == (0xe0, 3, {0x81: (3, 16), 0x82: (2, 512), 2: (2, 512)}), interfaces
    for alt, packet in enumerate((0, 9, 17, 25, 33, 49)):
        assert interfaces[1, alt] == (0xe0, 2, {0x83: (1, packet), 3: (1, packet)}), interfaces
    assert interfaces[2, 0] == (0xff, 2, {0x84: (2, 512), 4: (2, 512)}), interfaces
    assert len(interfaces) == 8
    # The radio model independently records the guest's SET_CONFIGURATION.
    assert machine.read32(board.wifi, network.RADIO_OFFSET + network.RADIO.size) == 1
    assert not board.uplinks.routers and not machine.read32(board.wifi, 0)
    print("PASS  EHCI1 internal radio configuration, Bluetooth and WLAN endpoints", flush=True)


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
        assert pixel(.5, .5) == "#ff8000" and pixel(.1, .25) == "#bfbfbf"

    def ready(port, mode):
        data = wire()
        rx, sound = data.get("receiver", {}), data.get("audio", {})
        return (rx.get("port") == port + 1 and rx["sampled"] and rx.get("avi")
                and rx.get("cadence", {}).get("ack", 0) >= 2
                and sound.get("mode") == mode and sound.get("clock_read")
                and packet()[4:6] == bytes([10, cables.SWITCH[port]]))

    def check_av(port, mode):
        wait(lambda: pcm.read_av(board.ram, port + 1, mode), f"AV mailbox HDMI {port+1} mode {mode}")
        loop = pcm.read_av(board.ram, port + 1, mode)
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
        stats = board_monitor.media_activity(board.video)["av"]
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
        data = wire()
        rx, sound = data["receiver"], data["audio"]
        assert data["switch"] == port + 1 and signal.matches_avi(rx["avi"]), rx
        assert data["active"] == port + 1 and data["route"] == "main"
        picture(port, signal)
        assert abs(rx["cadence"]["hz"] - float(signal.hz)) < .001, rx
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
            before = board_monitor.media_activity(board.video)["av"].timers
            QTest.qWait(100)
            assert board_monitor.media_activity(board.video)["av"].timers == before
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
        timing = os.pread(board.ram, 17, 0x100a0)
        status = os.pread(board.ram, 14, 0x100b4)
        assert timing[:4] == bytes([254, 6, 13, 0]) and status[:4] == bytes([254, 7, 10, 0])
        assert struct.unpack_from("<HHBB", timing, 7) == (
            signal.mode.width, signal.mode.height, 1, round(signal.hz)), timing
        assert status[4:7] == bytes([1, 1, 48]) and status[10] == (5 if signal.color == 3 else 1)
        print(f"PASS  HDMI 5  {signal.mode.resolution}  {signal.rate}  {signal.sampling}  converter status", flush=True)
    wait(lambda: "PCM status   48 kHz" in controls.probes.text(), "converter indication")
    check_volume()
    assert window.current == (5, signal.word)
    raw = light.light_status(board.video)
    assert raw["samples"] > samples and raw["measured"] == 0xabc and not raw["rejected"], raw
    assert not board_monitor.missing_starts(board.video)

    # Connecting a second cable cannot replace the selected picture.
    controls.port.setCurrentIndex(0)
    controls.plug.setCurrentIndex(2)
    wait(lambda: ready(0, 9), "simultaneous main and converter lock")
    assert window.current == (5, signal.word) and wire()["active"] == 5
    wait(lambda: "HDMI 1 · Receiver" in controls.probes.text(), "both HDMI reports")
    reports = controls.probes.text()
    assert reports.startswith("HDMI 5 · Converter\nRouted to panel") and "Sampled · no panel route" in reports
    assert "PCM status   48 kHz" in reports and "PCM 48 kHz · 24 bit" in reports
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
            loop = pcm.observe(wire(), board.ram)
            assert loop and (loop.port, loop.mode) == (5, expected)
        assert window.current == (5, signal.word) and ready(0, 9)
    controls.plug.setCurrentIndex(0)
    wait(lambda: wire()["released"][4] and not machine.read32(board.ram, pcm.REPORT),
         "HDMI 5 unplug stops AV while HDMI 1 stays connected")
    assert window.current is None and ready(0, 9)
    controls.plug.setCurrentIndex(2)
    wait(lambda: window.current == (5, signal.word), "reconnected HDMI 5")
    check_av(4, 7)
    print("PASS  HDMI 5 rates, 16-bit test samples and silence with HDMI 1 still locked", flush=True)

    # Only this generated card gives Menu, Info and Exit these meanings.
    # The ARM draws into one latched surface. Verify pixels, control words
    # and the desktop's stable two-capture reports independently.
    def overlay(port, kind, hidden):
        gate = "off" if hidden else "on"
        def ready():
            entries = [s for s in controls.history.toPlainText().splitlines() if " · overlay flips " in s]
            return (entries and f"HDMI {port} · Primary clear · {kind} ·" in entries[-1]
                    and f" · gate {gate} ·" in entries[-1] and window.overlay_hidden == hidden)

        wait(ready, f"HDMI {port} · {kind} · gate {gate}")
        state = board.observe()
        assert state["sockets"]["cables"]["active"] == port
        planes_on = state["plane_controls"]
        assert not planes_on.direct and planes_on.overlay[:2] == (not hidden, not hidden)
        assert pixel(.1, .25) == ("#000000" if kind == "Black overlay" and not hidden else "#bfbfbf")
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
    controls.port.setCurrentIndex(0)
    select(0)
    wait(lambda: window.current == (1, signals.DEFAULT), "IR switch while both inputs are active")
    check_av(0, 9)
    reports = controls.probes.text()
    assert reports.startswith("HDMI 1 · Receiver\nRouted to panel") and "HDMI 5 · Converter" in reports
    assert reports.count("Routed to panel") == 1
    assert latched == overlay(1, "Black overlay", True)
    controls.port.setCurrentIndex(4)
    select(4)
    assert latched == overlay(5, "Black overlay", True)
    press("menu", b"\x04\xfb\x4f\xb0")
    assert latched == overlay(5, "Black overlay", False)
    press("exit", b"\x04\xfb\x49\xb6")
    assert latched == overlay(5, "Black overlay", True)
    gates = board.observe()["gate_activity"]["ARM"]
    assert gates.full_on == gates.full_off == 2 and window.last[1] == opaque, gates
    print("PASS  HDMI 5 visible black, in-place clear, hidden black and return via HDMI 1", flush=True)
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


def check_diamond(pixels):
    """Pixel centers on the left edge belong to the shape. The right edge is exclusive."""
    background, clear, orange = (struct.pack("<I", c) for c in (0xff54e3ba, 0xff10202e, 0xffff8000))
    width, height = planes.STARTUP_SIZE
    assert len(pixels) == 4 * width * height
    for y in range(height):
        row = background * width
        if 72 <= y < 72 + 128:
            local_y = y - 72
            radius = min(local_y, 127 - local_y)
            tile = clear * (63 - radius) + orange * (2 * radius + 1) + clear * (64 - radius)
            row = background * 172 + tile + background * (width - 172 - 128)
        assert pixels[4 * width * y:4 * width * (y + 1)] == row, f"Unexpected GPU writeback on row {y}"


def exercise(board, window, *, export=None, pause=False, hdmi=False, usb_test=False):
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest

    boots = 0

    def mailbox():
        return controller.HEADER.unpack(os.pread(board.link, controller.HEADER.size, 0))[-1]

    def cores():
        return struct.unpack("<6I", os.pread(board.ram, 24, 0x10000))

    def frame_report():
        return struct.unpack("<5I", os.pread(board.ram, 20, 0x10020))

    def panel_report():
        return struct.unpack("<3I", os.pread(board.ram, 12, 0x10040))

    def light_read(level):
        sensor = light.light_status(board.video)
        return (sensor and sensor["measured"] == level and sensor["samples"] and
                int.from_bytes(os.pread(board.ram, 2, 0x1009c), "little") == level)

    def wait(condition, stage):
        deadline = time.monotonic() + 10
        while True:
            QTest.qWait(35)
            if board.error or not window.isVisible():
                raise RuntimeError(board.error or "Window closed before the check completed")
            if machine.read32(board.ram, 0x10100) >> 31:
                info = struct.unpack("<6I", os.pread(board.ram, 24, 0x10100))
                raise RuntimeError(f"eMMC loader stopped at step {info[0] & 0xff}, "
                                   f"CMD{info[-1] >> 24}, SDHCI status {info[-2]:#x}")
            if condition():
                return
            if time.monotonic() > deadline:
                if hdmi:
                    capture = board.observe()["sockets"]["cables"]
                    print("HDMI timeout", window.current, list(os.pread(board.ram, 4, 0x1004c)),
                          {key: capture.get(key) for key in
                           ("devices", "sense", "route", "active", "clock", "sampled", "switch")},
                          window.inputs.history.toPlainText().splitlines()[-6:], flush=True)
                if usb_test:
                    print(f"EHCI1 stage {machine.read32(board.ram, 0x12000):#x}, "
                          f"EHCI0 stage {machine.read32(board.ram, 0x100e0):#x}, "
                          f"descriptor {machine.read32(board.ram, 0x30048):#x}, "
                          f"xHCI stage {machine.read32(board.ram, 0x11000):#x}, "
                          f"event pointer {machine.read32(board.ram, 0x11024):#x}", flush=True)
                raise RuntimeError(f"Timeout during {stage}, processors {sorted(board.tasks)}, "
                                   f"sign-ins {cores()}, switches {planes.switches(board.video)}")

    def pixel(x, y):
        image = window.panel.grab().toImage()
        width = min(image.width(), image.height() * 16 / 9)
        height = width * 9 / 16
        return image.pixelColor(int(image.width() / 2 + width * (x - .5)),
                                int(image.height() / 2 + height * (y - .5))).name()

    def hint(text):
        if board.demo:
            assert text in window.activity.text(), window.activity.text()

    def amplifier(master, mute):
        # Independent observations from the C52, ARM I²C readback and device.
        desired = bytes((mute, master))
        readback = os.pread(board.ram, 4, 0x100c4)
        amp = board.observe()["sockets"]["amplifier"]
        return (mailbox()[8:10] == desired and readback[0] & 0x40 and
                readback[1:] == b"\0" + desired and amp and not amp["shutdown"] and
                amp["trim"] == "complete" and amp["master"] == master and
                amp["soft_mute"] == mute and amp["blocked"] == (3 if master == 255 else mute))

    def startup(stage):
        nonlocal boots
        boots += 1
        wait(lambda: window.panel.overlay.width() == 480 and window.remote.bridge.remote is not None
             and mailbox()[:3] == b"R\0\0" and cores() == (1, 1, 1, 1, 0x44, 0x41), stage)
        assert controller.clock_ticks(board.link) > 0 and window.status.text() == "Startup layer"
        cap0, port0, cap1, port1 = struct.unpack("<4I", os.pread(board.ram, 16, 0x100d0))
        assert cap0 & 255 == cap1 & 255 == 0x40, (cap0, cap1)
        assert bool(port0 & 1) == (board.usb.selected[0] != usb.EMPTY), (port0, board.usb.selected)
        assert port1 & 1, "Internal radio missing from EHCI1"
        if usb_test:
            check_radio(board)
            reports = board.observe()["usb_transfers"]
            assert reports
            xport = machine.read32(board.ram, 0x11020)
            assert bool(xport & 1) == (board.usb.selected[1] != usb.EMPTY), xport
            for i, (host, address) in enumerate((("EHCI0", 0x100e0), ("xHCI", 0x11000))):
                if board.usb.selected[i] == usb.EMPTY:
                    assert reports[i] is None
                    continue
                result = os.pread(board.ram, 20, address)
                state, signature, root, first, second = struct.unpack("<II4s4s4s", result)
                assert (state, signature, root) == (0x600d, 0xaa55, b"LUMO"), (
                    host, state, signature, root, xport, machine.read32(board.ram, 0x11024), reports)
                if board.usb.selected[i] == usb.UPDATE:
                    assert (first, second) == (b"USB ", b"demo"), result
                    files = (32, 8, 16, 8, (16, 8))
                else:
                    assert first[:2] == b"BM", result
                    # One reread, then a gap closed out of order.
                    files = (5120, 0, 4608, 0, (4608, 0))
                assert reports[i] == usb.Transfers(7, 10240, 512, 4096, *files), reports
                print(f"PASS  {host} FAT32 sectors, file rereads and distinct byte counts", flush=True)
        mcu = controller.activity(board.link)
        assert mcu.released and mcu.loaded and mcu.instructions >= 500000 and mcu.adc_samples, mcu
        data = board.observe()
        assert data["power"] == board.power
        writes = data["gate_activity"]
        assert writes["ARM"] == (1, 1, 1, 0, 0, 0, 0, 0), writes
        assert writes["Display"] == writes["AV"] == (0,) * 8, writes
        assert data["plane_controls"].overlay.global_on and data["plane_controls"].overlay.local_on
        assert "Plane flips" in window.inputs.probes.text() and "Watchdog" in window.inputs.probes.text()
        log = window.inputs.history.toPlainText().rsplit("Main power on", 1)[-1]
        assert all(label in log for label in ("ARM started", "Display MIPS started", "AV MIPS started",
                                               "First GPU draw", "Startup layer")), log
        # The always-on controller starts once. After several cycles
        # that event will have rolled out of the bounded history.
        if not board.power[1]:
            assert "C52 clock active" in log, log
        gp, pp = struct.unpack("<2I", os.pread(board.ram, 8, 0x10018))
        gpu = planes.graphics_activity(board.video)
        assert (gp, pp) == (3, 1), f"GPU completion bits GP={gp:#x} PP={pp:#x}, {gpu}"
        assert gpu["passes"] == 1 and not gpu["rejected"], gpu
        wait(lambda: frame_report()[0] > 1, "two display IRQ acknowledgments")
        count, stamp, _ = panel_report()
        wait(lambda: panel_report()[0] >= count + 2, "display MIPS panel interrupts")
        _, later, cause = panel_report()
        assert later > stamp and (cause >> 10) & 63 == 1 and not cause & 0x7c, panel_report()
        wait(lambda: machine.read32(board.ram, 0x1022c) >= 2, "display timer interrupts")
        services = machine.read32(board.ram, 0x1022c)
        activity = board_monitor.media_activity(board.video)
        assert set(activity) == {"display", "av"}, "Rebuild the engines to enable media counters"
        assert activity["display"].timers >= activity["display"].timer_clears >= services
        assert activity["display"].raises >= 2 and activity["av"].ports == ((1, 1, 1, 0),) * 3, activity
        ports = struct.unpack("<5I", os.pread(board.ram, 20, pcm.REPORT + 24))
        assert ports == (0x124, 0x6001aa55, 0x60020f0f, 0x600055aa, 0), ports
        clock = timing.read(board.video)
        assert clock.panel.boundaries >= 2 and clock.panel.cleared >= 2, clock.panel
        assert clock.irq.cpu[0] >= 2 and clock.irq.cpu[1:] == (0, 0, 0), clock
        assert clock.irq.edge and clock.irq.enabled and not clock.irq.untargeted, clock
        assert clock.raised[2] and clock.raised[3] and clock.cleared[2] and clock.cleared[3], clock
        assert frame_report()[4] & 0xc == 0xc
        wait(lambda: amplifier(0x30, 0), "TAS5707 trim and initial control readback")
        fine = os.pread(board.ram, 2, 0x100cc)
        assert (fine[0] & 3, fine[1] & 3) == (2, 0), "Fine volume readback failed. Run make engines."
        assert board.observe()["sockets"]["amplifier"]["fine"] == 0
        if raw := light.light_status(board.video):
            wait(lambda: light_read(raw["level"]), "sensor initialization and high/low byte read")
            current = light.light_status(board.video)
            assert current["inits"] == 1 and not current["rejected"] and not board_monitor.missing_starts(board.video)
        else:
            wait(lambda: board_monitor.missing_starts(board.video), "probe of disconnected light sensor")
            assert board_monitor.missing_starts(board.video) == ((1, 0x44, 1, 0),)
        check_diamond(window.last[1])
        assert pixel(.5, .5) == "#ff8000" and pixel(.475, .45) == "#10202e"
        assert pixel(.45, .5) == "#54e3ba" and pixel(.25, .5) == "#000000"
        hint("Press OK")
        wait(lambda: transfers_complete(board), "eMMC counters (run make engines to update)")
        check_storage(board, boots)
        if boots == 1:
            assert board.last_boot is None and window.inputs.period.isHidden()
        assert not window.cold_boot.isEnabled()
        assert "First eMMC write" in window.inputs.history.toPlainText()

    def connections():
        return tuple(os.pread(board.video, size, offset) for offset, size in (
            (cables.CABLES, 4), (cables.SOURCES, cables.GENERATORS.size),
            (cables.AUDIO_MODES, cables.AUDIO_GENERATORS.size), (light.LIGHT_INPUT, 4)))

    def press(name, expected):
        page = window.remote.page()
        wait(lambda: not board.remote.queue, "release preceding IR key")
        count = board.remote.transmitted
        previous = ir.state(board.link)[0]
        standby = board.standby
        clicked = [False]
        selector = "" if name in ("power", "input") else ".pad "
        if name in ("menu", "info", "exit"):
            selector = ".trio "
        script = f"""(() => {{
            if ('{name}' === 'input') document.getElementById('input').click()
            const key = document.querySelector('{selector}[data-key={name}]')
            if (!key || key.disabled) return false
            key.click()
            return true
        }})()"""
        def try_click():
            # Wait for WebChannel to enable the control. Only retry when
            # the preceding callback confirmed that no click was sent.
            if not clicked:
                return False
            result = clicked.pop()
            if result is True:
                return True
            assert result is False, f"Uncertain web remote click: {name}"
            page.runJavaScript(script, clicked.append)
            return False

        wait(try_click, f"web remote {name}")
        if name == "power":
            # A supply edge drops the queue before the end of a waveform.
            # Check the C52's actual completion word on either edge.
            def power_changed():
                request, complete = ir.state(board.link)
                return (request != previous and complete == request and board.standby != standby
                        and window.remote.bridge.wake == board.standby)
            wait(power_changed, "IR power transition")
        else:
            wait(lambda: board.remote.transmitted == count + 1, f"IR transmission {name}")
        frame = mailbox()[4:8]
        assert frame == expected, f"C52 received {frame.hex()} for {name}"

    def check_volume():
        assert amplifier(0x30, 0)
        assert struct.unpack("<6I", os.pread(board.video, 24, 40)) == (1, 1, 3, 0, 0, 0)
        for key, code, level, mask in (("volumeup", 2, 0x2e, 0), ("mute", 9, 0x2e, 3),
                                       ("volumedown", 3, 0x30, 3), ("mute", 9, 0x30, 0)):
            press(key, bytes((4, 251, code, code ^ 255)))
            wait(lambda: amplifier(level, mask), f"amplifier control readback after {key}")
            meter = [False]
            script = f"""document.getElementById('volume').textContent === '{round((208 - level) * 100 / 208)}'
                && document.getElementById('meter').classList.contains('muted') === {str(bool(mask)).lower()}"""

            def shown():
                if not meter:
                    return False
                if meter.pop():
                    return True
                window.remote.page().runJavaScript(script, meter.append)
                return False

            wait(shown, f"amplifier meter after {key}")
        before = board.remote.transmitted
        for key, level in ((keys.DOWN, 0x32), (keys.UP, 0x30)):
            window.keys.buttons[key].click()
            wait(lambda: not board.keypad.mask and amplifier(level, 0), f"rear {keys.BUTTONS[key]}")
        assert board.remote.transmitted == before
        assert mailbox()[:3] == b"R\0\0"
        counts = struct.unpack("<6I", os.pread(board.video, 24, 40))
        assert counts == (1, 7, 9, 0, 0, 0), counts
        controls = window.inputs
        previous = controls.topic.currentIndex()
        controls.topic.setCurrentIndex(controls.topic.findData("amp"))
        wait(lambda: "Gain writes   9" in controls.probes.text(), "amplifier counter report")
        for text in ("Serial      I²S", "Word size   24 bits", "Mute writes   7", "Rejected      0",
                     "Trim        complete"):
            assert text in controls.probes.text(), controls.probes.text()
        controls.topic.setCurrentIndex(previous)
        print("PASS  IR and rear volume, mute, TAS5707 control readback and web remote meter", flush=True)

    def check_volume_range():
        # Exercise the whole controller range after the final cold boot.
        # Send one IR command at a time and wait for ARM I²C readback.
        assert amplifier(0x30, 0)
        for button, expected in (("volumedown", [*range(50, 207, 2), 255, 255]),
                                 ("volumeup", [*range(206, -1, -2), 0])):
            for master in expected:
                count = board.remote.transmitted
                assert board.remote.submit(button)
                wait(lambda: board.remote.transmitted == count + 1 and amplifier(master, 0),
                     f"{button} to master {master:#04x}")
                if master in (255, 206, 0):
                    assert board.observe()["audio"]["level"] == {255: 0, 206: 1, 0: 100}[master]
        print("PASS  Full IR volume range, master mute, single-step return and both endpoints", flush=True)

    def check_stereo():
        from unittest.mock import patch
        controls = window.inputs
        window.show_ports.setChecked(True)
        controls.sections.button(0).click()
        controls.port.setCurrentIndex(0)
        test = controls.stereo
        with patch("sim.stereo.Output") as output:
            wait(lambda: test.loop is None and "Select HDMI" in test.note.text(), "off-screen stereo disabled")
            controls.route.click()
            wait(test.play.isEnabled, "routed AV PCM loop")
            assert test.loop.interrupts and test.loop.samples == pcm.reference(1, 1).samples
            controls.sections.button(1).click()
            controls.topic.setCurrentIndex(controls.topic.findData("capture"))
            wait(lambda: "AV messages" in controls.probes.text(), "AV interrupt monitor")
            controls.sections.button(0).click()
            output.assert_not_called()
            player = output.return_value
            player.poll.return_value = 0
            test.play.click()
            wait(lambda: player.poll.called, "stereo output started")
            assert player.poll.call_args.args == (.25,)
            press("volumeup", b"\x04\xfb\x02\xfd")
            wait(lambda: player.poll.call_args.args[0] > .25, "live amplifier volume")
            press("mute", b"\x04\xfb\x09\xf6")
            wait(lambda: not test.play.isEnabled() and not test.output, "mute stopped output")
            player.close.assert_called_once()
            press("mute", b"\x04\xfb\x09\xf6")
            wait(test.play.isEnabled, "unmute enabled manual playback")
            assert not test.output
            test.play.click()
            wait(window.pause.isEnabled, "running before pause")
            window.pause.trigger()
            assert board.held and not test.output and player.close.call_count == 2
            window.pause.trigger()
            wait(test.play.isEnabled, "stereo ready after resume")
            assert not test.output
            controls.port.setCurrentIndex(4)
            controls.plug.setCurrentIndex(2)
            choice = controls.source(4).audio
            choice.setCurrentIndex(choice.findData(5))
            choice.activated.emit(choice.currentIndex())
            controls.route.click()
            wait(test.play.isEnabled, "HDMI 5 stereo from converter status")
            assert test.loop.interrupts and test.loop.samples == pcm.reference(5, 4).samples
            assert "16-bit test at 44.1 kHz" in test.note.text()
            controls.sections.button(1).click()
            wait(lambda: "Test only    44.1 kHz · 16 bit" in controls.probes.text(), "converter test format")
            controls.sections.button(0).click()
            test.play.click()
            assert output.call_args.args[0].port == 5
            press("power", b"\x04\xfb\x08\xf7")
            assert not test.output and player.close.call_count == 3 and not test.play.isEnabled()
            controls.plug.setCurrentIndex(0)
            choice.setCurrentIndex(choice.findData(0))
            choice.activated.emit(choice.currentIndex())
            controls.port.setCurrentIndex(0)
            press("power", b"\x04\xfb\x08\xf7")
            controls.topic.setCurrentIndex(controls.topic.findData("overview"))
            startup("redraw after stereo check")
            assert not test.output and output.call_count == 3
        print("PASS  AV guest samples through the stereo control, live volume, mute, pause and standby", flush=True)

    def check_cold_boot():
        from unittest.mock import patch
        assert window.cold_boot in window.session_menu.actions()
        assert not window.speeds.menuAction().isVisible()
        original = board.tasks.copy()
        card, link = board.card, board.link
        plugs = connections()
        window.keys.buttons[keys.POWER].click()
        wait(window.cold_boot.isEnabled, "standby for a cold boot")
        assert board.standby and board.tasks == {"mcu": original["mcu"]}
        previous = board.card_io
        last = board.last_boot
        divisor, started = board.clock_divisor, board.started
        assert window.speeds.menuAction().isVisible() and window.speeds.isEnabled()
        options = {a.data(): a for a in window.speeds.actions() if a.isVisible()}
        assert set(options) == set(machine.CLOCK_DIVISORS) - {divisor}
        new = 1 if divisor > 1 else 2
        ticks = controller.clock_ticks(board.link)
        # Refuse a staged processor. The old controller must resume
        # unchanged, the disk must not have executed the boot program.
        with (patch.object(board.clocks["arm"], "running", return_value=True),
              patch("sim.desktop.QMessageBox.warning") as warning):
            options[new].trigger()
        warning.assert_called_once()
        wait(lambda: controller.clock_ticks(board.link) > ticks, "standby controller restored")
        assert board.standby and board.tasks == {"mcu": original["mcu"]} and board.link == link
        assert os.pread(card, demo.COUNTER.size, demo.COUNTER_OFFSET) == counter(boots)
        assert not board.clocks["arm"].channel and board.card_io == previous and connections() == plugs
        assert (board.clock_divisor, board.started) == (divisor, started)
        before, host = board.elapsed_ns, time.monotonic_ns()
        with patch("sim.desktop.QMessageBox.warning") as warning:
            (options[new] if pause or board.demo else window.cold_boot).trigger()
        warning.assert_not_called()
        expected = new if pause or board.demo else divisor
        assert board.clock_divisor == expected and not window.speeds.menuAction().isVisible()
        assert (" speed" in window.mode.text()) == (expected != 1)
        assert board.last_boot is last and last.divisor == divisor
        assert 0 <= board.elapsed_ns - before <= time.monotonic_ns() - host + 100_000_000
        assert board.card == card and board.link != link and board.keypad.link == board.link
        assert original["mcu"].poll() is not None and not window.cold_boot.isEnabled()
        startup("cold boot from current card")
        assert all(board.tasks[name] is not task and task.poll() is not None for name, task in original.items())
        assert "Cold boot" in window.inputs.history.toPlainText()
        assert board.power == (0, 0) and connections() == plugs and ir.state(board.link) == (0, 0)
        if expected != divisor:
            def clocks():
                report = timing.read(board.video)
                timers = board_monitor.media_activity(board.video)
                return (controller.clock_ticks(board.link) / controller.CLOCK_HZ,
                        report.ms / 1000, report.panel.ms / 1000, board.elapsed_ns / 1e9,
                        timers["display"].timers / 100)

            start = clocks()
            host = time.monotonic()
            QTest.qWait(520)
            duration = (time.monotonic() - host) / expected
            for first, now in zip(start, clocks(), strict=True):
                assert abs(now - first - duration) < .1, (first, now, duration)
            press("left", b"\x04\xfb\x47\xb8")
            print(f"PASS  Retried with clock divisor {expected}, clocks and IR agree with the new rate", flush=True)
        print("PASS  Rejected launch restored standby, cold boot replaced C52 and kept the working card", flush=True)

    startup("startup plane")
    print("PASS  ARM × 4, display and AV MIPS, C52, Utgard shader draw and startup layer", flush=True)
    print("PASS  Display MIPS panel interrupts, advancing timestamps and clears", flush=True)
    print("PASS  AV shared register writes and cross-port replies with independent counters", flush=True)
    if hdmi:
        assert window.inputs.stereo.isHidden() and not board.demo
        check_receivers(board, window, wait, pixel, check_volume, press)
        press("ok", b"\x04\xfb\x44\xbb")
        wait(lambda: planes.direct_path(board.bus) and window.panel.image.width() == 1920
             and window.panel.overlay.width() == planes.STARTUP_SIZE[0], "direct plane after HDMI")
        wait(lambda: timing.read(board.video).irq.unmask_to_ack_ns is not None,
             "post-mask acknowledgment with a sampled HDMI source")
        clock = timing.read(board.video)
        # A matching main timing read on HDMI 1 at both endpoints.
        # The independent HDMI 5 receiver has already released its lock.
        assert clock.interval and clock.interval.before == clock.interval.after == 0x11, clock
        assert clock.interval.boundaries >= clock.irq.disabled_pulses >= 6, clock
        pulses = clock.irq.disabled_pulses
        assert clock.interval.receivers == ((pulses, pulses),) + ((0, 0),) * 4, clock
        print(f"PASS  HDMI 1 timing matched at both endpoints and all {pulses} masked IRQ 116 rises",
              flush=True)
        assert pixel(.25, .5) == "#163159" and pixel(.5, .5) == "#ff8000"
        return
    if initial := light.light_status(board.video):
        controls = window.inputs
        previous = controls.sections.checkedId()
        controls.sections.button(1).click()
        for level in (0, light.LIGHT_MAX, initial["level"]):
            controls.slider.setValue(level)
            wait(lambda: light_read(level) and f"Light read  {level}" in controls.probes.text(),
                 f"sensor sample {level}")
        assert "First light sample" in controls.history.toPlainText()
        controls.sections.button(previous).click()
        print("PASS  Guest light measurements at zero, full scale and the original level", flush=True)

    def connect(index, choice):
        control = window.inputs.usb_controls[index]
        position = control.findData(choice)
        assert position >= 0
        control.setCurrentIndex(position)
        control.activated.emit(position)
        assert not window.inputs.usb_note.text(), window.inputs.usb_note.text()

    has_update = usb.UPDATE in board.usb.drives
    if has_update:
        assert board.usb.inserted() == {"update"}
        connect(1, usb.SAMPLE)
        assert board.usb.inserted() == {"update", "sample1"}
        connect(0, usb.EMPTY)
        assert board.usb.inserted() == {"sample1"}
        connect(1, usb.UPDATE)
        connect(0, usb.SAMPLE)
        assert board.usb.inserted() == {"sample0", "update"}
        if usb_test:
            assert all(s and not s.commands for s in board.usb.transfers())
        print("PASS  Read-only USB update and sample drive on both sockets", flush=True)

    if pause:
        connected = board.cables.devices[0] > 1
        if connected:
            wait(lambda: board.observe()["sockets"]["cables"].get("receiver", {}).get("sampled"),
                 "receiver before pause")
        wait(window.pause.isEnabled, "clock controls")
        running = window.mode.text()
        window.pause.trigger()
        assert not board.error and board.held and not window.timer.isActive(), board.error
        assert window.pause.text() == "Resume" and not window.keys.live
        assert not any(monitor.running() for monitor in board.clocks.values())
        ticks = controller.clock_ticks(board.link)
        frozen_media = board_monitor.media_activity(board.video)
        start = board.started
        before = board.elapsed_ns
        checks = window.inputs.checks
        assert checks.plan.isHidden() and checks.plan.count() == 1 and checks.plan.currentData() == "current"
        cables_before = board.cables.devices.copy()
        checks.run.click()
        assert not window.sweep and board.cables.devices == cables_before and checks.summary.text()
        before_panel = window.show_ports.isChecked(), window.show_remote.isChecked()
        previous = window.inputs.sections.checkedId()
        window.show_ports.setChecked(True)
        window.inputs.sections.button(1).click()
        topic = window.inputs.topic
        for key, label in (("storage", "Bytes written  512"), ("display", "CPU accepted"), ("gpu", "Rect groups"),
                           ("panel", "Overlay       Startup"),
                           ("media", "Port 3   1 / 1 / 1"),
                           ("i2c", "No unanswered starts" if initial else "i2c-1 · 0x44"),
                           ("capture", "HDMI 1" if connected else "Waiting for HDMI"),
                           ("overview", "Watchdog")):
            topic.setCurrentIndex(topic.findData(key))
            assert label in window.inputs.probes.text(), window.inputs.probes.text()
        window.inputs.sections.button(previous).click()
        window.show_ports.setChecked(before_panel[0])
        window.show_remote.setChecked(before_panel[1])
        QTest.qWait(330)
        assert controller.clock_ticks(board.link) == ticks and board.elapsed_ns == before
        assert board_monitor.media_activity(board.video) == frozen_media
        assert not window.remote.bridge.key("ok") and not window.inputs.port.isEnabled()
        resumed_at = time.monotonic()
        window.pause.trigger()
        assert board.held is None and window.timer.isActive() and not board.error, board.error
        assert window.mode.text() == running and window.inputs.port.isEnabled()
        assert all(monitor.running() for monitor in board.clocks.values())
        assert board.started - start >= 300_000_000
        wait(lambda: controller.clock_ticks(board.link) > ticks, "C52 resume")
        elapsed = (controller.clock_ticks(board.link) - ticks) * board.clock_divisor / controller.CLOCK_HZ
        assert elapsed <= time.monotonic() - resumed_at + .12, "C52 replayed paused ticks"
        print("PASS  Session pause, three QEMU clocks and C52 stopped, input held off and resume", flush=True)

    press("left", b"\x04\xfb\x47\xb8")
    assert mailbox()[:3] == b"R\0\0" and window.panel.image.isNull()
    assert amplifier(0x30, 0)
    if board.demo:
        check_volume()
        press("input", b"\x04\xfb\x2f\xd0")
        assert mailbox()[:3] == b"R\0\0" and window.panel.image.isNull()
    assert pixel(.5, .5) == "#ff8000" and pixel(.25, .5) == "#000000"
    press("ok", b"\x04\xfb\x44\xbb")
    wait(lambda: window.panel.image.width() == 1920, "IR command and direct display")
    wait(lambda: frame_report()[3] != 0, "resumed mixer interrupt")
    clock = timing.read(board.video)
    # The guest sees a pending distributor bit yet no eligible interrupt
    # on the CPU interface until the line is unmasked.
    assert frame_report()[1:4] == (1 << 20, 1023, 116), (frame_report(), clock)
    assert clock.first_mask == 0x0c and clock.irq.disabled_pulses, clock
    assert clock.irq.disable_ms <= clock.first_ms <= clock.irq.resume_ms, clock
    assert clock.irq.resume_ack_ms >= clock.irq.resume_ms > 0, clock
    assert clock.irq.unmask_to_ack_ns is not None and clock.irq.unmask_to_ack_ns >= 0, clock
    assert clock.interval and clock.interval.duration_ns > 0, clock
    assert clock.interval.boundaries >= clock.irq.disabled_pulses >= clock.interval.pending, clock
    assert clock.interval.receivers is not None, clock
    assert clock.interval.panel_edges <= clock.panel.boundaries, clock
    assert board.observe()["graphics"]["blits"] > 0
    assert clock.irq.enabled and clock.irq.enables == 2 and clock.irq.disables == 1
    print("PASS  Primary switch while masked, pending IRQ 116 and CPU acknowledgment after unmask", flush=True)
    hint("Press Input")
    assert mailbox()[:2] == b"RI"
    assert pixel(.5, .5) == "#ff8000" and pixel(.25, .5) == "#163159"
    print("PASS  Web remote, C52 decoding of Left and OK, direct 4K target with overlay", flush=True)
    QTest.qWait(400)

    window.keys.buttons[keys.INPUT].click()
    wait(lambda: window.panel.overlay.isNull() and planes.switches(board.video)[0] & 3 == 2,
         "keypad and converter display")
    assert mailbox()[:3] == b"RIK"
    assert window.status.text() == "Primary graphics"
    hint("Press Power for standby")
    assert [pixel(x, .5) for x in (.2, .5, .8)] == ["#54e3ba", "#65adff", "#ffbc59"]
    assert window.panel.image.pixelColor(0, 0).name() == "#10202e"
    print("PASS  Input contact at C52, GE2D fills and converter scanout", flush=True)
    QTest.qWait(450)
    wait(lambda: not board.keypad.mask, "Input release")

    # Only the uploaded controller drives power. Observe the real processes
    # and the device-facing cable words, independently of the UI state.
    original = board.tasks.copy()
    if export:
        assert window.save_card in window.session_menu.actions() and not window.save_card.isEnabled()
    ticks = controller.clock_ticks(board.link)
    plugs = connections()
    power = window.keys.buttons[keys.POWER]
    if board.demo:
        QTest.mousePress(power, Qt.LeftButton)
        wait(lambda: board.standby, "held Power")
        QTest.qWait(450)
        assert board.keypad.mask == keys.POWER and board.power == (1, 0)
        assert not window.cold_boot.isEnabled()
        QTest.mouseRelease(power, Qt.LeftButton)
    else:
        power.click()
    wait(lambda: board.standby and not board.keypad.mask, "standby and Power release")
    assert not window.pause.isEnabled()
    assert board.power == (1, 0) and board.tasks == {"mcu": original["mcu"]}
    assert all(original[name].poll() is not None for name in ("arm", "display", "av"))
    assert controller.clock_ticks(board.link) > ticks and original["mcu"].poll() is None
    assert cores() == (0,) * 6 and planes.switches(board.video) == (0, 0)
    cleared = timing.read(board.video)
    assert panel_report() == (0, 0, 0) and cleared.panel.cleared == 0
    assert cleared.interval is None and not machine.read32(board.video, timing.RECEIVERS_AT)
    assert not board_monitor.media_activity(board.video)
    assert planes.graphics_activity(board.video)["passes"] == 0
    assert window.status.text() == "Standby" and window.last is None and window.panel.screen_off
    controls = window.inputs
    events = controls.history.toPlainText()
    assert "Screen off" in events and "Screen on" not in events.rsplit("Standby", 1)[-1], events
    report = board.last_boot
    assert report is not None and set(report.topics) == set(board_monitor.TOPICS)
    assert "Masked IRQ samples" in report.topics["display"]
    assert "DRM and secure-world behavior" in report.topics["limits"]
    assert 0 < report.seconds <= board.elapsed_ns / 1e9 and report.divisor == board.clock_divisor
    assert not controls.period.isHidden() and controls.live.isChecked()
    controls.topic.setCurrentIndex(controls.topic.findData("controller"))
    assert "Stops         1" in controls.probes.text() and "Restarts      0" in controls.probes.text()
    trace = controller.power_trace(board.link, board.power)
    assert trace and trace.edge == "Supply fell" and trace.stopped_at > 0, trace
    assert "Stop signal   Supply fell" in report.topics["controller"]
    assert "Stopped boot  0 watchdog requests" in report.topics["controller"]
    assert "ARM       2 / 2 · 1 / 1" in report.topics["panel"]
    assert "ARM       0 / 0 · 0 / 0" in report.topics["panel"]
    asleep = controller.activity(board.link)
    wait(lambda: controller.activity(board.link).adc_samples > asleep.adc_samples,
         "C52 still sampling contacts in standby")
    controls.topic.setCurrentIndex(controls.topic.findData("panel"))
    assert "Standby · panel off" in controls.probes.text()
    controls.previous.click()
    for topic, expected in (("panel", "Primary       Page 2"), ("gpu", "GPU passes     1"),
                            ("storage", "Bytes written  512"), ("media", "Port 3   1 / 1 / 1"),
                            ("amp", "Trims         1"), ("controller", "Stops         1"),
                            ("overview", "Plane flips")):
        controls.topic.setCurrentIndex(controls.topic.findData(topic))
        assert expected in controls.probes.text() and "At " in controls.probes.text(), controls.probes.text()
    assert controls.ambient.isHidden()
    controls.live.click()
    assert "At " not in controls.probes.text() and not controls.ambient.isHidden()
    print("PASS  Last boot retained panel, GPU, AV and storage readings after power loss", flush=True)
    hint("Press Power to wake")
    assert pixel(.5, .5) == "#000000" and connections() == plugs

    if export:
        from unittest.mock import patch
        from sim import firmware
        assert window.save_card.isEnabled()
        with (patch("sim.launcher.QFileDialog.getSaveFileName", return_value=(str(export), "")),
              patch("sim.launcher.card_saved") as saved,
              patch("sim.launcher.QMessageBox.warning") as warning):
            window.save_card.trigger()
        warning.assert_not_called()
        saved.assert_called_once_with(window, export)
        assert window.timer.isActive() and board.standby
        with firmware.open_image(export, board.model) as (info, stream):
            assert info.format == "raw" and info.size == board.model.card_bytes
            size = demo.HANDOFF + demo.PAYLOAD
            assert stream.read(size) == os.pread(board.card, size, 0)
            stream.seek(demo.COUNTER_OFFSET)
            assert stream.read(demo.COUNTER.size) == counter(1)
        print("PASS  Save card in standby, full size, boot region and guest write", flush=True)

    window.keys.buttons[keys.POWER].click()
    startup("wake and redraw")
    if export:
        assert not window.save_card.isEnabled()
    assert board.power == (1, 1) and board.tasks["mcu"] is original["mcu"]
    assert board.last_boot is report
    assert "Restarts      0" in report.topics["controller"]
    assert "Restarts      1" in board_monitor.describe("controller", board.observe(), ())
    assert "Running boot  0 watchdog requests" in board_monitor.describe("controller", board.observe(), ())
    log = window.inputs.history.toPlainText()
    assert "Standby" in log and "Main power on" in log and log.count("ARM started") == 2, log
    assert all(board.tasks[name] is not original[name] for name in ("arm", "display", "av"))
    assert connections() == plugs and not board.standby and not window.panel.screen_off
    if has_update:
        assert board.usb.inserted() == {"sample0", "update"}
    print("PASS  Rear Power, C52 standby, fresh ARM and MIPS start, GPU redraw and retained inputs", flush=True)
    if board.demo:
        assert window.keys.hint.text() == "ADC test"
        press("ok", b"\x04\xfb\x44\xbb")
        wait(lambda: window.panel.image.width() == 1920, "direct display after wake")
        press("input", b"\x04\xfb\x2f\xd0")
        wait(lambda: window.panel.overlay.isNull() and planes.switches(board.video)[0] & 3 == 2,
             "web remote Input")
        assert mailbox()[:3] == b"RIK" and pixel(.5, .5) == "#65adff"
        for cycle in (2, 3):
            press("power", b"\x04\xfb\x08\xf7")
            assert board.power == (cycle, cycle-1) and board.tasks == {"mcu": original["mcu"]}
            assert not window.remote.bridge.key("home") and pixel(.5, .5) == "#000000"
            press("power", b"\x04\xfb\x08\xf7")
            startup("IR wake")
            assert board.power == (cycle, cycle) and connections() == plugs
        print("PASS  Held rear Power, IR Input ordering and IR Power from bars and startup", flush=True)
        check_stereo()
    second_only = usb_test and pause
    if second_only:
        connect(0, usb.EMPTY)
        assert board.usb.inserted() == {"update"}
    check_cold_boot()
    if board.demo:
        check_volume_range()
    if has_update:
        assert board.usb.inserted() == ({"update"} if second_only else {"sample0", "update"})
        connect(1, usb.EMPTY)
        if not second_only:
            connect(0, usb.EMPTY)
        assert board.usb.inserted() == set()
        if second_only:
            print("PASS  Cold boot read xHCI with EHCI0 empty", flush=True)
        else:
            print("PASS  Preserved USB media across wake and cold boot, disconnected both drives", flush=True)
    if pause:
        wait(window.pause.isEnabled, "pause after wake")
        window.pause.trigger()
        assert board.held and not any(monitor.running() for monitor in board.clocks.values())
        print("PASS  Paused again after wake for shutdown", flush=True)


def through_picker(lifetime, app, programs, card, package=None):
    from PySide6.QtCore import QMimeData, QPointF, QTimer, Qt, QUrl
    from PySide6.QtGui import QDropEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QInputDialog
    from sim.board import Bench
    from sim.launcher import CardDialog, Session

    bench = Bench(lifetime.enter_context(contextlib.ExitStack()), level=1234)
    session = Session(lifetime, bench, programs)
    first = session.window
    first.show()
    first.raise_()
    first.activateWindow()
    QTest.qWait(350)
    first.inputs.sections.button(1).click()
    first.inputs.port.setCurrentIndex(2)
    source = first.inputs.source(0)
    initial = source.word
    source.size.setCurrentIndex(source.size.count() - 1)
    source.size.activated.emit(source.size.currentIndex())
    source.audio.setCurrentIndex(1)
    source.audio.activated.emit(source.audio.currentIndex())
    word, audio = source.word, source.audio.currentData()
    assert word != initial and word == bench.cables.devices[0]
    assert audio == 1 and audio == bench.cables.audio[0]
    errors = []

    def name_file():
        prompt = app.activeModalWidget()
        if isinstance(prompt, QInputDialog):
            prompt.setTextValue("Example card")
            prompt.accept()

    def choose(cancel):
        dialog = app.activeModalWidget()
        try:
            assert isinstance(dialog, CardDialog)
            assert dialog.keep.isChecked() and dialog.speed.currentData() == 2
            if card is None:
                from unittest.mock import patch
                with patch("sim.demo.subprocess.run", side_effect=FileNotFoundError):
                    dialog.example.click()
                assert "Clang" in dialog.note.text() and not dialog.start.isEnabled()
                assert dialog.guest is None and dialog.example.isEnabled()
                dialog.example.click()
            elif package:
                dialog.choose_paths([package])
                assert not dialog.start.isEnabled() and "needs" in dialog.note.text()
                data = QMimeData()
                data.setUrls([QUrl.fromLocalFile(str(p)) for p in (package, card)])
                drop = QDropEvent(QPointF(10, 20), Qt.CopyAction, data, Qt.LeftButton, Qt.NoModifier)
                dialog.dropEvent(drop)
                assert drop.isAccepted() and dialog.start.isEnabled()
                assert dialog.base.location() == card and dialog.update_slot.location() == package
                QTimer.singleShot(50, name_file)
                dialog.base.save.click()
                assert dialog.base.saved.currentText() == "Example card"
                dialog.path.clear()
                dialog.base.saved.setCurrentIndex(1)
                dialog.base.saved.activated.emit(1)
                assert dialog.base.location() == card
                assert dialog.base.manage.isVisible() and not dialog.base.save.isVisible()
                dialog.base.forget.trigger()
                assert not dialog.library.entries() and card.is_file()
                dialog.start.click()
            else:
                dialog.path.setText(str(card))
                if cancel:
                    QTimer.singleShot(0, dialog.cancel.click)
                dialog.start.click()
            if not cancel:
                assert dialog.guest is not None, dialog.note.text()
        except BaseException as exc:
            errors.append(exc)
            if dialog:
                dialog.reject()

    for cancel in ((False,) if card is None or package else (True, False)):
        QTimer.singleShot(100, lambda cancel=cancel: choose(cancel))
        first.open_card.click()
        if errors:
            raise errors[0]
        if cancel:
            assert session.window is first and first.isVisible() and first.timer.isActive()
            assert not bench.error
    window = session.window
    board = window.board
    assert not board.driver and board.clock_divisor == 2
    assert board.demo == (card is None) == ("CPU demo" in window.mode.text())
    assert board.cables.devices[0] == word == window.inputs.source(0).word
    assert board.cables.audio[0] == audio == window.inputs.source(0).audio.currentData()
    assert light.light_status(board.video)["level"] == 1234
    assert window.inputs.sections.checkedId() == 1 and window.inputs.port.currentIndex() == 2
    window.inputs.sections.button(0).click()
    scene = ("Four-region ZIP card, library and update" if package else
             "Missing compiler, CPU demo" if card is None else "Cancel, gzip card")
    print(f"PASS  {scene}, clock, HDMI settings and light sensor handoff", flush=True)
    return session


def main(programs=machine.PROGRAMS, *, picker=False, example=False, update=False, library=False,
         pause=False, hdmi=False, folder=False):
    if not __debug__:
        raise SystemExit("Run with Python assertions enabled")
    if not (programs / "SHA256SUMS").is_file():
        raise SystemExit("Build the emulator first with make fetch and make engines")
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as directory:
        work = Path(directory)
        card = None if example else demo.create_card(work, usb_test=update, mixer_test=hdmi)
        if not (example or folder or picker or library or hdmi or update):
            check_loader_rejection(card, programs)
        if folder:
            # Preserve the SDMA payload and the counter in a separate user region.
            parts = work / "card regions"
            parts.mkdir()
            for name, size in reversed(profile.DEFAULT.regions):
                with (parts / name).open("xb") as region:
                    if name in ("boot0", "user"):
                        with card.open("rb") as source:
                            if name == "boot0":
                                region.write(source.read(demo.HANDOFF + demo.PAYLOAD))
                            else:
                                source.seek(demo.COUNTER_OFFSET)
                                region.seek(demo.COUNTER_SECTOR * 512)
                                region.write(source.read(demo.COUNTER.size))
                    region.truncate(size)
            card.unlink()
            card = parts
        if picker:
            packed = work / "bench card.img.gz"
            with card.open("rb") as src, gzip.open(packed, "wb", compresslevel=1) as dest:
                shutil.copyfileobj(src, dest, machine.COPY_CHUNK)
            card.unlink()
            card = packed
        if library:
            packed = work / "test card.zip"
            with card.open("rb") as source, zipfile.ZipFile(
                    packed, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=1) as archive:
                offset = profile.DEFAULT.card_bytes
                for name, size in reversed(profile.DEFAULT.regions):
                    offset -= size
                    source.seek(offset)
                    with archive.open(f"example/{name}.img", "w", force_zip64=True) as dest:
                        for pos in range(0, size, machine.COPY_CHUNK):
                            dest.write(source.read(min(machine.COPY_CHUNK, size - pos)))
            card.unlink()
            card = packed
        before = card.stat() if card else None
        package = None
        if update or library:
            package = work / "synthetic.zip"
            with zipfile.ZipFile(package, "w") as archive:
                archive.writestr("demo.utv", b"USB storage test")
                archive.writestr("updatelogic.txt", b"demo.utv")
        originals = {}
        for path in (card if picker or library else None, package):
            if path:
                with path.open("rb") as stream:
                    originals[path] = hashlib.file_digest(stream, "sha256").digest()
        os.environ.update(XDG_CONFIG_HOME=directory, XDG_DATA_HOME=directory, XDG_CACHE_HOME=directory)
        from PySide6.QtCore import QEvent
        from sim.desktop import Window, application
        app = application()
        with contextlib.ExitStack() as stack:
            session = None
            if picker or example or library:
                session = through_picker(stack, app, programs, card, package)
                window = session.window
                board = window.board
            else:
                board = machine.Machine(stack, card, programs=programs, update=package, level=0xabc if hdmi else None)
                window = Window(board)
                window.mode.setText("CPU boot check  ·  Synthetic card")
                window.show()
                window.raise_()
                window.activateWindow()
            try:
                exercise(board, window, export=work / "new card.img" if picker or library else None,
                         pause=pause, hdmi=hdmi, usb_test=update)
                if session:
                    window.end_session.trigger()
                    assert session.window is not window and session.window.board.driver
                    assert session.window.isVisible() and session.window.timer.isActive()
                    assert all(task.poll() is not None for task in board.tasks.values())
                    assert session.window.board.cables.devices == board.cables.devices
                    assert light.light_status(session.window.board.video)["level"] == 1234
                    print("PASS  End session restored the bench and stopped all processors", flush=True)
            finally:
                # QTest drives this check without app.exec(). Dispose of the
                # current and replaced web views while Qt Quick is still live.
                active = session.window if session else window
                active.close()
                active.deleteLater()
                app.sendPostedEvents(None, QEvent.DeferredDelete)
                app.processEvents()
        assert all(task.poll() is not None for task in board.tasks.values())
        if picker or library:
            check_saved(work / "new card.img", programs)
        if card:
            assert os.path.samestat(before, card.stat()) and before.st_mtime_ns == card.stat().st_mtime_ns
        for path, digest in originals.items():
            with path.open("rb") as stream:
                assert hashlib.file_digest(stream, "sha256").digest() == digest
        if originals:
            print("PASS  All selected archives unchanged")
        print("PASS  CPU processes stopped and disposable session closed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    variant = parser.add_mutually_exclusive_group()
    variant.add_argument("--picker", action="store_true", help="Load a gzip card through the hardware bench")
    variant.add_argument("--demo", action="store_true", help="Start the interactive demo through the bench")
    variant.add_argument("--hdmi", action="store_true", help="Test five HDMI inputs, IR and scanout through the guest")
    variant.add_argument("--usb", action="store_true", help="Hotplug a synthetic update and a sample drive")
    variant.add_argument("--library", action="store_true", help="Load a zipped full card and a USB update together")
    variant.add_argument("--folder", action="store_true", help="Boot a folder with separate card regions")
    parser.add_argument("--pause", action="store_true", help="Pause, resume and close with the CPUs stopped")
    args = parser.parse_args()
    if args.hdmi and args.pause:
        parser.error("Use --hdmi without --pause")
    main(picker=args.picker, example=args.demo, update=args.usb, library=args.library,
         pause=args.pause, hdmi=args.hdmi, folder=args.folder)
