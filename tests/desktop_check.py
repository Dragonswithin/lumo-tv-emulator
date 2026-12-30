# SPDX-License-Identifier: GPL-2.0-or-later
"""A brief visible bench check. No CPU guest, card, device, network or physical input."""

import argparse
import contextlib
from dataclasses import replace
import os
from pathlib import Path
import sys
import tempfile
import time
import traceback
from unittest.mock import patch

from sim.board import Bench
from sim import profile, sx7a_signals as signals, sx7b_display as planes


def overlay_visibility():
    import struct
    from types import SimpleNamespace
    from PySide6.QtGui import QColor, QImage
    from sim import sx7_display as display, sx7a_cables
    from sim.desktop import Panel, Window
    from tests.test_mixer import MixerHistory

    board = MixerHistory()
    try:
        board.setUp()
        # The main chip's picture is shown, not HDMI 5, which has no overlay.
        os.pwrite(board.video, struct.pack("<I", 5), sx7a_cables.FRC)
        board.cover = None
        board.main_lost = False
        panel = Panel()
        panel.resize(640, 360)
        panel.pattern = QImage(640, 360, QImage.Format_RGB32)
        panel.pattern.fill(0xff00ff00)
        view = SimpleNamespace(board=board, panel=panel, mixer=board.history, last=None,
                               current=board.picture, inputs=SimpleNamespace(record=[].append),
                               layers="", overlay_hidden=False, source_cover=lambda: board.cover)
        os.pwrite(board.ram, bytes((0, 0, 0, 255)) * (display.SIZE // 4), board.overlay)
        def gates(global_on, local_on, expected, primary=0):
            os.pwrite(board.bus, bytes([global_on << 1 | primary << 2]), display.PLANE + 0x1803)
            os.pwrite(board.bus, bytes([primary << 2]), planes.SX7A_OSD + 0x40)
            os.pwrite(board.bus, bytes([local_on << 2]), display.PLANE + 0x840)
            Window.render_planes(view)
            image = panel.grab().toImage().convertToFormat(QImage.Format_RGB32)
            reference = QImage(image.size(), QImage.Format_RGB32)
            reference.fill(QColor(expected))
            assert image == reference, (global_on, local_on, primary, expected)

        gates(0, 0, "#000000")  # no previous enable
        gates(0, 0, "#00ff00", primary=1)  # only the converter primary is open
        # With the identical hidden page, a retune can still cover the
        # input in black. Panel off must also mask an opaque graphics page.
        board.cover = "#000000"
        gates(0, 0, "#000000", primary=1)
        assert view.overlay_hidden and panel.overlay.isNull()
        board.cover = None
        gates(0, 0, "#00ff00", primary=1)
        gates(1, 0, "#000000", primary=1)
        gates(0, 0, "#000000")  # no stale decision from the primary
        gates(1, 1, "#000000")
        gates(0, 1, "#000000")
        gates(0, 0, "#00ff00")
        # Change the primary in place behind a black page. A pending
        # descriptor must keep the previous frame until both layers settle.
        os.pwrite(board.bus, bytes([1]), display.PLANE + 0x821)
        os.pwrite(board.ram, bytes((0, 0, 255, 255)) * (display.SIZE // 4), board.primary)
        gates(0, 0, "#00ff00")
        assert view.mixer.visibility.waiting == "overlay"
        os.pwrite(board.bus, bytes(1), display.PLANE + 0x821)
        gates(0, 0, "#ff0000")
        # The converter adds the primary above the main picture, so an
        # open overlay shows only where the primary is transparent.
        os.pwrite(board.ram, bytes((255, 0, 0, 255)) * (display.SIZE // 4), board.overlay)
        gates(0, 0, "#ff0000", primary=1)
        for alpha, shown, hidden in ((255, "#ff0000", "#ff0000"), (128, "#80007f", "#807f00"),
                                     (0, "#0000ff", "#00ff00")):
            os.pwrite(board.ram, bytes((0, 0, 255, alpha)) * (display.SIZE // 4), board.primary)
            gates(1, 1, shown, primary=1)
            gates(0, 0, hidden, primary=1)
        gates(1, 1, "#0000ff", primary=1)
        panel.blank(True)
        gates(1, 1, "#000000", primary=1)
        assert not view.overlay_hidden and not panel.overlay.isNull()
        panel.blank(False)
        # Keep both planes open at the same addresses. Only the alpha of
        # the black overlay changes in these three snapshots.
        for alpha, expected in ((255, "#000000"), (128, "#007f00"), (0, "#00ff00")):
            os.pwrite(board.ram, bytes((0, 0, 0, alpha)) * (display.SIZE // 4), board.overlay)
            gates(1, 1, expected, primary=1)
        gates(0, 0, "#00ff00", primary=1)
        # No HDMI signal. An eight-lane request for the two-lane menu
        # loses the picture and the overlay, but leaves the primary (layer
        # 2) visible. Test a translucent menu over blue video and graphics.
        def converter(state):
            os.pwrite(board.video, struct.pack("<I", state), planes.FRCX_SCREEN)
            off, board.cover, board.main_lost = planes.converter_output(board.video)
            panel.blank(off)

        os.pwrite(board.ram, bytes((255, 0, 0, 255)) * (display.SIZE // 4), board.overlay)
        os.pwrite(board.ram, bytes((0, 0, 255, 128)) * (display.SIZE // 4), board.primary)
        gates(1, 1, "#80007f", primary=1)
        converter(planes.MAIN_LOST)
        gates(1, 1, "#800000", primary=1)
        assert view.overlay_hidden and not panel.image.isNull()
        converter(planes.SCREEN_OFF)
        gates(1, 1, "#000000", primary=1)
        converter(0)
        gates(1, 1, "#80007f", primary=1)
        os.pwrite(board.ram, bytes(display.SIZE), board.primary)
        # While the converter shows HDMI 5, only the primary arrives there.
        os.pwrite(board.video, struct.pack("<I", 6), sx7a_cables.FRC)
        os.pwrite(board.ram, bytes((0, 0, 0, 255)) * (display.SIZE // 4), board.overlay)
        gates(1, 1, "#00ff00", primary=1)
        assert view.overlay_hidden and view.layers == "Transparent graphics"
        os.pwrite(board.video, struct.pack("<I", 5), sx7a_cables.FRC)
        gates(1, 1, "#000000", primary=1)
        gates(0, 0, "#00ff00", primary=1)
        # Switch the stopped overlay to 720p and back at the same address.
        # A red guard follows each active blue row in the padded case.
        for flip, pitch in ((14, 5120), (18, 7680)):
            board.switches(5, flip)
            os.pwrite(board.video, struct.pack("<I", pitch), planes.SX7A_LATCHED_HD_STRIDE)
            row = b"\xff\0\0\xff" * 1280 + b"\0\0\xff\xff" * ((pitch - 5120) // 4)
            os.pwrite(board.ram, row * 720, board.overlay)
            word = 0x01400000 | pitch // 16
            for i, value in ((4, word), (18, word), (5, 0x02ab02aa), (12, 0x050002d0)):
                os.pwrite(board.bus, struct.pack("<I", value), display.PLANE + 0x800 + 4 * i)
            gates(1, 1, "#0000ff", primary=1)
            assert (panel.overlay.width(), panel.overlay.height()) == (1280, 720)
            gates(0, 0, "#00ff00", primary=1)
        board.table(display.PLANE + 0x800, board.overlay)
        os.pwrite(board.video, bytes(4), planes.SX7A_LATCHED_HD_STRIDE)
        board.switches(5, 21)
        os.pwrite(board.ram, b"\0\0\xff\xff" * (display.SIZE // 4), board.overlay)
        gates(1, 1, "#ff0000", primary=1)
        assert (panel.overlay.width(), panel.overlay.height()) == (1920, 1080)
        gates(0, 0, "#00ff00", primary=1)
        # Without the converter path both planes share the main mixer,
        # where the overlay is the upper one.
        red, blue = (bytes(p) * (display.SIZE // 4) for p in ((0, 0, 255, 255), (255, 0, 0, 255)))
        for direct, expected in ((False, "#ff0000"), (True, "#0000ff")):
            panel.present(red, None, blue, direct=direct)
            assert panel.grab().toImage().pixelColor(320, 180).name() == expected
        # No intermediate standby frame. Simulate a new processor with
        # an incomplete overlay and the same cable.
        panel.inspect(True)
        view.native = SimpleNamespace(setChecked=panel.inspect)
        board.last_boot = object()
        os.pwrite(board.bus, bytes([1]), display.PLANE + 0x821)
        Window.reset_scanout(view)
        Window.render_planes(view)
        assert view.mixer_boot is board.last_boot and view.mixer.visibility.waiting == "overlay"
        assert not view.overlay_hidden and not panel.native and view.current is view.last is None
        assert panel.image.isNull() and panel.overlay.isNull() and panel.pattern.isNull()
        print("PASS  Overlay gates, black video fill, panel off, stable frame and restart")
    finally:
        board.doCleanups()


def hub_input():
    """A synthetic menu on layer 2, with a real bench receiver behind it.

    sx7a_frcx.c checks the converter commands that publish MAIN_LOST and
    the black cover. Supply those observations here at the panel boundary.
    """
    import struct
    from types import SimpleNamespace
    from PySide6.QtGui import QImage
    from sim import sx7_display as display, sx7a_cables as cables
    from sim.desktop import Panel, Window
    from tests.test_scanout import ScanoutMemory

    with contextlib.ExitStack() as stack:
        bench = Bench(stack, cables.Cables())
        guest = ScanoutMemory()
        guest.bus, guest.video = bench.bus, bench.video
        guest.ram = bench.disk("sx7ram", 1024)
        guest.monitor, guest.driver, guest.last_boot = bench.monitor, False, None
        primary, overlay = planes.SX7A_BUFFERS[0], 0x2a000000
        guest.table(planes.SX7A_OSD, primary)
        guest.table(display.PLANE + 0x800, overlay)
        os.pwrite(guest.video, struct.pack("<I", overlay), planes.SX7A_LATCHED_OVERLAY)
        os.pwrite(guest.bus, b"\x06", display.PLANE + 0x1803)
        os.pwrite(guest.bus, b"\x04", planes.SX7A_OSD + 0x40)
        os.pwrite(guest.bus, b"\x04", display.PLANE + 0x840)
        # Translucent red top half, fully transparent bottom. Neither the
        # moving source nor an opaque blue layer 1 may show through.
        os.pwrite(guest.ram, b"\0\0\xff\x80" * (display.SIZE // 8), primary)
        os.pwrite(guest.ram, b"\xff\0\0\xff" * (display.SIZE // 4), overlay)
        panel, reference = Panel(), Panel()
        panel.resize(640, 360)
        view = SimpleNamespace(board=guest, panel=panel, native=SimpleNamespace(setChecked=panel.inspect),
                               inputs=SimpleNamespace(record=[].append), source_cover=lambda: guest.cover)
        Window.reset_scanout(view)
        black = QImage(640, 360, QImage.Format_RGB32)
        black.fill(0xff000000)
        menu = black.copy()
        menu.bits()[:640 * 180 * 4] = b"\0\0\x80\xff" * (640 * 180)
        ns = 0

        def advance(ticks):
            nonlocal ns
            for _ in range(ticks):
                ns += 20_000_000
                bench.advance(ns)
            return bench.observe()["sockets"]["cables"]

        def render(state, cover=1):
            os.pwrite(guest.video, struct.pack("<I", state), planes.FRCX_SCREEN)
            os.pwrite(guest.video, bytes([cover]), planes.FRCX_COVER)
            guest.screen_off, guest.cover, guest.main_lost = planes.converter_output(guest.video)
            wire = bench.observe()["sockets"]["cables"]
            picture = (1, wire["devices"][0]) if wire.get("active") == 1 and not bench.standby else None
            Window.render_source(view, picture)
            Window.render_planes(view)
            panel.blank(guest.screen_off or bench.standby)
            # capture() deliberately omits screen power. For standby use
            # the painted widget and account for the desktop pixel ratio.
            if panel.screen_off:
                return panel.grab().toImage().scaled(640, 360).convertToFormat(QImage.Format_RGB32)
            return panel.capture(640)

        assert "active" not in advance(40)
        guest.switches(5, 9)
        assert render(planes.MAIN_LOST) == menu and view.current is None
        bench.monitor.motion(0, True)
        for i, (word, width, height, rate) in enumerate(((0x8010, 1920, 1080, 60),
                                                         (0x803f, 1920, 1080, 120),
                                                         (0x8061, 3840, 2160, 60))):
            bench.cables.connect(bench.video, cables.packet(0, word))
            wire = advance(40)
            assert wire["active"] == 1 and abs(wire["cadence"]["hz"] - rate) < .01
            assert render(planes.MAIN_LOST) == menu and view.current == (1, word)
            first = view.publication[3]
            advance(3)
            assert render(planes.MAIN_LOST) == menu and view.publication[3] > first
            guest.switches(9 + 8 * i, 0)  # retire layer 1 before restoring the raster
            assert render(0, cover=2) == menu
            guest.switches(0, 0)
            shown = render(0)
            assert panel.pattern.size().toTuple() == (width, height)
            reference.set_pattern(bench.monitor.read(0, word), signals.SOURCES[0][word].mode)
            assert shown == reference.capture(640) and shown != menu
            advance(3)
            assert render(0) != shown
            guest.switches(13 + 8 * i, 13 + 4 * i)
            assert render(planes.MAIN_LOST) == menu

        bench.action("power")
        assert bench.standby and render(0) == black
        guest.last_boot = object()
        Window.reset_scanout(view)
        bench.action("power")
        assert not bench.standby and advance(10)["active"] == 1
        assert render(planes.MAIN_LOST) == menu and view.current == (1, 0x8061)
        print("PASS  Hub menu, live HDMI hidden, 1080p60/120 and 2160p60 restored, standby and Hub wake")


def video_window():
    """Draw half of a two-color source into the guest's scaler window, then stretch its left side."""
    from PySide6.QtGui import QColor, QImage
    from sim.desktop import Panel
    from sim.sx7a_window import Window as Placement

    panel = Panel()
    panel.resize(640, 360)
    panel.present(None, None)
    row = b"\0\0\xff\xff" * 32 + b"\xff\0\0\xff" * 32
    panel.set_frame(row * 36, 64, 36)
    def colors(*points):
        image = panel.grab().toImage()
        return [image.pixelColor(x * image.width() // 640, y * image.height() // 360).name() for x, y in points]
    corners = (20, 20), (600, 20), (20, 340), (600, 340)
    assert colors(*corners) == ["#ff0000", "#0000ff"] * 2
    panel.place(Placement((0, 0, .5, 1), (.5, 0, .5, .5)))
    assert colors(*corners, (330, 170), (310, 170), (330, 190)) == [
        "#000000", "#ff0000", "#000000", "#000000", "#ff0000", "#000000", "#000000"]
    panel.place(Placement((0, 0, 1, 1), (0, 0, 1, 1), ((0, .5, 0, .8), (.5, .5, .8, .2))))
    assert colors((20, 20), (490, 340), (530, 20), (620, 340)) == ["#ff0000", "#ff0000", "#0000ff", "#0000ff"]
    panel.place(None)
    assert colors(*corners) == ["#ff0000", "#0000ff"] * 2
    print("PASS  Video window, source crop, uneven stretch and aspect fit without a window")


def decoder_cover():
    """The firmware's cover also hides decoded video, but not HDMI 5, which passes another mixer."""
    import struct
    from types import SimpleNamespace
    from sim.desktop import Window

    with tempfile.TemporaryFile() as bus:
        bus.truncate(256 << 20)
        board = SimpleNamespace(cover=None, driver=False, demo=False, bus=bus.fileno())
        view = SimpleNamespace(board=board, current=None, frame=(1, 2), hdcp_waits=lambda: False, scaler_unset=lambda: False)
        for name in ("main_source", "mixed_source"):
            setattr(view, name, getattr(Window, name).__get__(view))
        for word, cover in ((0x8000002c, "#000000"), (0x8000002e, None), (0, None)):
            os.pwrite(board.bus, struct.pack("<I", word), 0x09560000)
            assert Window.source_cover(view) == cover, hex(word)
        os.pwrite(board.bus, struct.pack("<I", 0x8000002c), 0x09560000)
        for current, frame, cover in (((1, 2), None, "#000000"), ((5, 2), (1, 2), None), (None, None, None)):
            view.current, view.frame = current, frame
            assert Window.source_cover(view) == cover, (current, frame)
    print("PASS  Cover over decoded video")


def late_lines():
    """Draw a source whose left half starts 16 columns late, as at 2160p, and whose right half does not."""
    from sim.desktop import Panel
    from sim.sx7a_line_start import Line, pieces

    panel = Panel()
    panel.present(None, None)
    red, blue, white = b"\0\0\xff\xff", b"\xff\0\0\xff", b"\xff\xff\xff\xff"
    names = {(255, 0, 0): "R", (0, 0, 255): "B", (255, 255, 255): "W", (0, 0, 0): "-", (0, 135, 0): "G"}
    # In floating point 58 / 112 * 112 + 1 / 112 * 112 is more than 59, so
    # the held white column also tests that nothing of the next blends in.
    panel.set_frame((red * 56 + blue * 2 + white + blue * 53) * 63, 112, 63)
    def colors(*columns, row=0):
        image = panel.capture(560)
        def name(x):
            seen = image.pixelColor(round(5 * x + 2), 5 * row + 2).getRgb()
            return next((name for color, name in names.items() if max(abs(a - b) for a, b in zip(seen, color)) < 9), "?")
        return "".join(map(name, columns))
    assert colors(0, 55, 56, 58, 59, 111) == colors(0, 55, 56, 58, 59, 111, row=62) == "RRBWBB"
    lines = Line(0, 0, 56, 16, 59, 58, 64, 68, 68), Line(52, 56, 112, 0, 60, 3, 64, 68, 68)
    before = panel.pictures
    panel.start_late(pieces(lines, 112, 63))
    panel.start_late(pieces(lines, 112, 63))
    assert panel.pictures == before + 1
    # The picture, its held column, zero samples, the next line, then the
    # right half. The last seven lines of the left half are empty.
    assert colors(0, 39, 40, 42, 43, 45, 47.4, 48, 51, 52, 55, 56, 58, 59, 111) == "RRBWWWWGGRRBWBB"
    assert colors(0, 47.4, 55, 56, row=55) == "RWGB" and colors(0, 47, 55, 56, row=56) == "GGGB"
    # A single unit fills the rest with black.
    panel.start_late(pieces((Line(0, 0, 112, 16, 112, None, 118, 122, 124),), 112, 63))
    assert colors(0, 95, 96, 101, 102, 105, 106, 107, 108, 111) == "RB--GG--RR"
    panel.start_late(())
    assert colors(0, 55, 56, 58, 59, 111) == "RRBWBB"
    print("PASS  Late lines, held samples, green bars and an unaffected half")


def model_switch(session):
    from sim.launcher import CardDialog
    first = session.window
    selector = first.model
    assert selector.count() == 3 and selector.currentData() == profile.DEFAULT.code
    selector.activated.emit(0)
    assert session.window is first
    with patch("sim.launcher.QMessageBox.warning") as warning:
        selector.setCurrentIndex(2)
        selector.activated.emit(2)
    warning.assert_called_once()
    assert session.window is first and first.timer.isActive() and selector.currentIndex() == 0
    selector.setCurrentIndex(1)
    selector.activated.emit(1)
    second = session.window
    assert second is not first and second.board.model.code == "LAB-2"
    assert second.model.currentData() == "LAB-2" and second.model.currentText() == "Test LAB-2"
    assert second.remote.bridge.preferences_key == "remote/LAB-2"
    out = []
    while True:
        second.remote.page().runJavaScript("document.getElementById('tvName')?.textContent", out.append)
        while not out:
            yield
        if out.pop() == "LAB-2":
            break
        yield
    dialog = CardDialog(second, session.programs)
    assert dialog.library.path.name == "LAB-2.json" and dialog.update_slot.isHidden()
    dialog.deleteLater()
    second.model.setCurrentIndex(0)
    second.model.activated.emit(0)
    yield
    assert session.window.board.model is profile.DEFAULT
    assert session.window.isVisible() and session.window.timer.isActive()
    print("PASS  Model switch, unavailable backend, per-model library and remote")


def stereo_checks(window):
    """The normal desktop check never opens a host sound device."""
    controls = window.inputs
    controls.sections.button(0).click()
    controls.port.setCurrentIndex(0)
    test = controls.stereo
    choice = controls.source(0).audio
    assert test.isHidden()

    def select(mode):
        choice.setCurrentIndex(choice.findData(mode))
        choice.activated.emit(choice.currentIndex())

    with patch("sim.stereo.Output") as output:
        select(9)
        while not test.play.isEnabled():
            yield
        output.assert_not_called()
        assert test.isVisible() and test.loop.rate == 48000 and not test.loop.interrupts
        output.side_effect = ImportError("missing")
        test.play.click()
        yield
        assert "Qt Multimedia" in test.note.text() and not test.output
        output.side_effect = RuntimeError("No test device")
        test.play.click()
        yield
        assert test.note.text() == "No test device" and not test.output
        output.side_effect = None
        player = output.return_value
        player.poll.return_value = 0
        test.play.click()
        yield
        assert "Left" in test.note.text() and test.output is player
        player.poll.return_value = 1
        yield
        assert "Right" in test.note.text()
        player.poll.return_value = 2
        yield
        assert "Both" in test.note.text()
        player.poll.return_value = None
        yield
        player.close.assert_called_once()
        assert not test.output and test.play.isEnabled()
        player.poll.return_value = 0
        test.play.click()
        select(5)
        assert not test.output and player.close.call_count == 2
        while not test.play.isEnabled():
            yield
        assert test.loop.rate == 44100
        test.play.click()
        controls.port.setCurrentIndex(4)
        assert not test.output and test.isHidden() and player.close.call_count == 3
        controls.port.setCurrentIndex(0)
        while not test.play.isEnabled():
            yield
        test.play.click()
        controls.plug.setCurrentIndex(0)
        assert not test.output and test.isHidden() and player.close.call_count == 4
        controls.plug.setCurrentIndex(2)
        select(0)
        while not window.current:
            yield
        assert test.isHidden()
        controls.port.setCurrentIndex(4)
        controls.plug.setCurrentIndex(2)
        choice = controls.source(4).audio
        select(6)
        assert test.isVisible() and not test.play.isEnabled()
        controls.route.click()
        while not test.play.isEnabled():
            yield
        assert (test.loop.port, test.loop.mode) == (5, 4)
        assert "16-bit test at 44.1 kHz" in test.note.text()
        test.play.click()
        yield
        assert test.output is player
        select(0)
        assert not test.output and test.isHidden() and player.close.call_count == 5
        controls.plug.setCurrentIndex(0)
        controls.port.setCurrentIndex(0)
        controls.route.click()
        while not window.current or window.current[0] != 1:
            yield
    print("PASS  Receiver and converter stereo tests, unavailable output, format change and disconnect")


def motion_checks(window):
    from PySide6.QtCore import QPointF

    controls, panel = window.inputs, window.panel
    monitor = window.board.monitor
    first = window.publication
    original = panel.pattern.copy()
    assert first and first[3] == 0 and window.current == (1, signals.DEFAULT)
    window.native.setChecked(True)
    pan = panel.pan = QPointF(-45, 12)
    controls.plug.setCurrentIndex(controls.plug.findText("Moving pattern"))
    assert monitor.moving == 1 and not controls.sources.isHidden()
    controls.port.setCurrentIndex(4)
    assert controls.plug.currentData() == 0
    controls.port.setCurrentIndex(0)
    assert controls.plug.currentText() == "Moving pattern"
    last = first
    for _ in range(4):
        while window.publication == last:
            yield
        status = window.publication
        assert status[:2] == first[:2] and status[3] > last[3]
        assert panel.native and panel.pan == pan and panel.pattern != original
        assert bytes(panel.pattern.constBits()) == monitor.read(0, signals.DEFAULT, expected=status)
        last = status
    # A writer updating a picture must not interrupt the drag, clear the
    # chart or publish half a new picture.
    frame = panel.pattern
    with patch.object(monitor, "status", return_value=None):
        window.render_source(window.current)
    assert window.publication == last and panel.pattern is frame
    controls.plug.setCurrentIndex(controls.plug.findText("Test pattern"))
    while window.publication[3]:
        yield
    assert window.publication[:2] == first[:2] and panel.pattern == original
    assert panel.native and panel.pan == pan and monitor.moving == 0
    window.native.setChecked(False)
    print("PASS  Moving HDMI frames, stable lock, native pan and restoration of static pixels")


def hdmi_checks(window):
    board = window.board
    while window.current is None or not window.remote.bridge.remote:
        yield
    window.show_ports.setChecked(True)
    yield from motion_checks(window)
    yield from stereo_checks(window)
    window.inputs.sections.button(2).click()
    checks = window.inputs.checks
    initial = (board.port, board.cables.devices.copy(), board.cables.audio.copy(), window.current)
    checks.port.setCurrentIndex(4)
    checks.plan.setCurrentIndex(checks.plan.findData("chroma"))
    checks.run.click()
    assert window.sweep and not window.keys.live and not window.open_card.isEnabled()
    assert not window.remote.bridge.key("ok") and not window.inputs.sections.button(0).isEnabled()
    while window.sweep:
        yield
    assert checks.total == checks.passed == checks.rows.count() == 10
    assert {r.sampling for r in checks.results} == {"4:4:4", "4:2:2", "4:2:0"}
    assert all(r.port == 4 and r.released and r.packet for r in checks.results)
    assert "Converter" in checks.detail.text()
    assert (board.port, board.cables.devices, board.cables.audio, window.current) == initial
    checks.port.setCurrentIndex(1)
    checks.plan.setCurrentIndex(checks.plan.findData("formats"))
    checks.run.click()
    while not checks.results and window.sweep:
        yield
    assert window.sweep and board.port == 1
    checks.run.click()
    assert not window.sweep and checks.summary.text().startswith("Stopped")
    assert (board.port, board.cables.devices, board.cables.audio, window.current) == initial
    assert window.keys.live and window.open_card.isEnabled() and window.remote.bridge.remote == board.remote
    before = board.remote.transmitted
    checks.plan.setCurrentIndex(checks.plan.findData("current"))
    checks.run.click()
    assert not checks.results and "pattern" in checks.summary.text()
    checks.port.setCurrentIndex(0)
    checks.run.click()
    assert checks.passed == len(checks.results) == 1 and checks.results[0].released is None
    assert "AVI" in checks.detail.text() and board.remote.transmitted == before
    print("PASS  HDMI 5 sampling, HDMI 2 cancellation, restored HDMI 1 and passive inspection")


def library_dialogs(window, root):
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication, QInputDialog, QMessageBox
    from sim.launcher import CardDialog, card_saved
    from sim.library import Library
    temp = Path(root)
    lib = Library(window.board.model)
    card = temp / "card.img"
    with card.open("wb") as output:
        output.truncate(window.board.model.card_bytes)

    def name():
        box = QApplication.activeModalWidget()
        assert isinstance(box, QInputDialog) and box.textValue() == card.name
        box.setTextValue("Setup")
        box.accept()

    def confirm(save):
        box = QApplication.activeModalWidget()
        assert isinstance(box, QMessageBox) and box.defaultButton() == box.button(QMessageBox.Close)
        if save:
            QTimer.singleShot(75, name)
            next(b for b in box.buttons() if box.buttonRole(b) == QMessageBox.ActionRole).click()
        else:
            box.close()

    for save in (False, True):
        QTimer.singleShot(75, lambda: confirm(save))
        card_saved(window, card)
        assert bool(lib.entries()) == save and card.exists()
        yield
    moved = card.rename(temp / "moved.img")
    # Make the Boot button visible in a bench-only installation. No CPU is started.
    (temp / "SHA256SUMS").touch()
    dialog = CardDialog(window, temp)
    dialog.show()
    slot = dialog.base
    slot.saved.setCurrentIndex(1)
    slot.saved.activated.emit(1)
    assert not dialog.start.isEnabled() and "Locate" in dialog.note.text()
    yield
    # An unrelated ZIP now at the old path must not become the user's USB update.
    import zipfile
    with zipfile.ZipFile(card, "w") as replacement:
        replacement.writestr("example.utv", b"example")
    slot.select_saved()
    assert not dialog.start.isEnabled() and not dialog.update_slot.location()
    assert "changed type" in dialog.note.text() and slot.saved.currentText() == "Setup"
    with patch("sim.launcher.QFileDialog.getOpenFileName", return_value=(str(moved), "")):
        slot.locate_action.trigger()
    assert slot.saved.currentText() == "Setup" and slot.location() == moved
    assert dialog.start.isEnabled() and not slot.problem
    assert lib.entries()[0].path == str(moved)
    yield
    slot.forget.trigger()
    assert not lib.entries() and moved.is_file()
    folder = temp / "split card"
    folder.mkdir()
    for name, size in window.board.model.regions:
        with (folder / name).open("xb") as output:
            output.truncate(size)
    assert slot.browse.menu() and not dialog.update_slot.browse.menu()
    with patch("sim.launcher.QFileDialog.getExistingDirectory", return_value=str(folder)):
        slot.browse_folder.trigger()
    assert slot.location() == folder and dialog.start.isEnabled()
    with patch("sim.launcher.choose_name", return_value="Split card"):
        slot.save.click()
    assert lib.entries()[0].path == str(folder)
    relocated = folder.rename(temp / "moved card")
    slot.select_saved()
    assert not dialog.start.isEnabled() and "Locate" in dialog.note.text()
    with patch("sim.launcher.QFileDialog.getExistingDirectory", return_value=str(relocated)):
        slot.locate_folder.trigger()
    assert slot.saved.currentText() == "Split card" and slot.location() == relocated
    assert dialog.start.isEnabled() and lib.entries()[0].path == str(relocated)
    yield
    # Every session starts offline. An uplink choice warns before booting.
    from sim import network
    assert dialog.network.currentData() == "offline" and dialog.network.isVisible()
    assert network.WARNING not in dialog.note.text()
    dialog.network.setCurrentIndex(dialog.network.findData("wifi"))
    assert dialog.note.text() == network.WARNING and dialog.start.isEnabled()
    yield
    dialog.network.setCurrentIndex(dialog.network.findData("offline"))
    assert network.WARNING not in dialog.note.text()
    slot.forget.trigger()
    assert not lib.entries() and relocated.is_dir()
    dialog.close()
    print("PASS  Save privately, remember on request, locate and forget moved files and card folders")


def main(*, profiles=False, hdmi=False, library=False):
    with contextlib.ExitStack() as stack:
        tmp = stack.enter_context(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv."))
        os.environ.update(XDG_CONFIG_HOME=tmp, XDG_DATA_HOME=tmp, XDG_CACHE_HOME=tmp)
        from PySide6.QtCore import QTimer, Qt
        from PySide6.QtTest import QTest
        from sim.desktop import application
        from sim.launcher import CardDialog, Session
        app = application()
        overlay_visibility()
        hub_input()
        video_window()
        decoder_cover()
        late_lines()
        if profiles:
            second = replace(profile.DEFAULT, code="LAB-2", brand="Test", update_format=None)
            missing = replace(profile.DEFAULT, code="LAB-3", brand="Test", backend="unavailable")
            stack.enter_context(patch.object(profile, "MODELS", profile.registry(profile.DEFAULT, second, missing)))
        board = Bench(stack.enter_context(contextlib.ExitStack()), level=532)
        session = Session(stack, board)
        window = session.window
        window.show()
        window.raise_()
        window.activateWindow()
        result = []
        errors = []
        page = window.remote.page()
        page.javaScriptConsoleMessage = lambda level, msg, line, url: errors.append(f"JS line {line} · {msg}")

        def fail(*exc):
            traceback.print_exception(*exc)
            app.exit(1)

        def scenario():
            while window.current is None or not window.remote.bridge.remote:
                yield
            assert window.current == (1, signals.DEFAULT)
            assert window.panel.pattern.size().width() == 1920
            assert board.values[3] & 4095 == 532
            assert window.remote.bridge.remote == board.remote
            assert window.open_card and window.session_menu is None
            window.resize(965, 610)
            yield
            window.show_ports.setChecked(True)
            yield
            assert window.width() == 965 and window.inputs.isVisible() and not window.remote.isVisible()
            assert window.inputs.port.isVisible() and not window.inputs.probes.isVisible()
            window.inputs.port.setCurrentIndex(4)
            window.inputs.plug.setCurrentIndex(2)
            QTest.keyClick(window.inputs.sections.button(1), Qt.Key_Space)
            assert window.inputs.probes.isVisible() and not window.inputs.port.isVisible()
            window.inputs.slider.setValue(2244)
            window.show_remote.setChecked(True)
            yield
            assert window.remote.isVisible() and not window.inputs.isVisible()
            window.resize(1180, 620)
            yield
            window.show_ports.setChecked(True)
            window.inputs.sections.button(0).click()
            yield
            assert window.remote.isVisible() and window.inputs.isVisible()
            assert window.inputs.port.currentIndex() == 4 and window.inputs.slider.value() == 2244
            assert window.keys.chord.width() > 160
            assert all(key.width() >= 72 for key in window.keys.buttons.values())
            print("PASS  Compact and wide layouts, grouped controls and retained settings")
            window.native.click()
            assert window.panel.native
            window.native.click()
            while True:
                page.runJavaScript("typeof bridge !== 'undefined' && !!bridge && state.ready === true", result.append)
                while not result:
                    yield
                if result.pop() is True:
                    break
                yield
            page.runJavaScript("document.querySelector('#wheel [data-key=ok]').click()")
            while board.last_key != "ok":
                yield
            assert board.values[2] == 68
            assert board.values[3] & 4095 == 2244
            assert "Bench started" in window.inputs.history.toPlainText()
            assert window.inputs.history.maximumBlockCount() == 64
            window.inputs.route.click()
            while window.current != (5, signals.DEFAULT) or board.remote.transmitted != 2:
                yield
            assert board.last_key == "hdmi5"
            assert window.inputs.history.toPlainText().count("HDMI 5 active") == 1
            assert not window.panel.pattern.isNull()
            QTest.mouseClick(window.panel, Qt.LeftButton)
            assert window.panel.hasFocus()
            QTest.keyClick(window.panel, Qt.Key_Right)
            while board.remote.transmitted < 3:
                yield
            assert board.last_key == "right"
            QTest.keyClick(window.panel, Qt.Key_Left, Qt.ControlModifier)
            QTest.keyClick(window.panel, Qt.Key_Return)
            while board.remote.transmitted < 4:
                yield
            assert board.last_key == "ok"
            window.inputs.port.setFocus()
            QTest.keyClick(window.inputs.port, Qt.Key_Up)
            yield
            assert window.inputs.port.currentIndex() == 3 and board.remote.transmitted == 4
            window.inputs.port.setCurrentIndex(4)
            assert not window.restore.isEnabled()
            print("PASS  Display arrows and Enter transmit IR only with display focus")
            hold = window.keys.hold
            QTest.mousePress(hold, Qt.LeftButton)
            assert hold.isDown() and window.keys.mask == window.keys.chord.currentData()
            # Exercise the liveness check with a real pressed button.
            window.keys.repeat()
            yield
            assert board.keypad.mask == window.keys.chord.currentData(), (
                board.keypad.mask, window.keys.mask, hold.isDown(), window.isActiveWindow())
            QTest.mouseRelease(hold, Qt.LeftButton)
            assert not hold.isDown() and not window.keys.mask
            while board.keypad.mask:
                yield
            window.inputs.plug.setCurrentIndex(0)
            yield
            assert window.current is None and window.panel.pattern.isNull()
            assert window.panel.slate
            board.action("screenoff")
            yield
            assert window.panel.screen_off
            assert window.panel.grab().toImage().pixelColor(0, 0).name() == "#000000"
            board.action("exit")
            yield
            assert not window.panel.screen_off and window.panel.slate
            # Converter color sits behind the OSD and can change without a flip.
            startup = b"\x00\xff\x00\xff" * (planes.STARTUP_BYTES // 4)
            window.panel.present(None, "#ff0000", startup)
            for color in ("#ff0000", "#0000ff"):
                window.panel.set_cover(color)
                frame = window.panel.grab().toImage()
                x, y = frame.width() // 2, frame.height() // 2
                assert frame.pixelColor(x, y).name() == "#00ff00"
                assert frame.pixelColor(x - min(x, y) // 2, y).name() == color
            assert not errors, errors
            print("PASS  Display, web remote, input, light, key combination, unplug, blanking and cover")
            update = Path(tmp) / "example.utv"
            update.write_bytes(b"synthetic")
            dialog = CardDialog(window, Path(tmp) / "no-engines", [update])
            dialog.show()
            yield
            assert dialog.setup.isVisible() and "needs" in dialog.note.text()
            assert not any(button.isVisible() for button in (dialog.speed, dialog.keep, dialog.example, dialog.start))
            assert dialog.update_slot.save.isVisible() and dialog.base.save.isHidden()
            assert dialog.update_slot.location() == update and not dialog.library.path.exists()
            dialog.reject()
            dialog.deleteLater()
            print("PASS  Library-only view hides boot controls and explains the missing base")
            controls = window.inputs
            history = controls.history
            bar = history.verticalScrollBar()
            for i in range(64):
                controls.record(f"Event {i}")
            controls.sections.button(1).click()
            window.resize(1180, 820)
            yield
            assert history.blockCount() == 64 and bar.maximum() == bar.value() > 0
            window.resize(1180, 620)
            yield
            assert bar.value() == bar.maximum()
            bar.setValue(8)
            first = history.firstVisibleBlock().text()
            controls.sections.button(0).click()
            for i in range(3):
                controls.record(f"New event {i}")
            controls.sections.button(1).click()
            yield
            assert history.firstVisibleBlock().text() == first
            bar.setValue(bar.maximum())
            controls.record("Latest event")
            yield
            assert history.blockCount() == 64 and bar.value() == bar.maximum()
            print("PASS  Recent events follow resizes and retain a scrolled position across tabs")

        if profiles:
            steps = model_switch(session)
        elif hdmi:
            steps = hdmi_checks(window)
        elif library:
            steps = library_dialogs(window, tmp)
        else:
            steps = scenario()
        deadline = time.monotonic() + 9

        def step():
            if time.monotonic() > deadline or session.window.board.error:
                raise RuntimeError(session.window.board.error or f"Desktop timeout at line {steps.gi_frame.f_lineno}, {errors}")
            if next(steps, False) is False:
                session.window.close()
                app.exit(0)
            else:
                QTimer.singleShot(65, step)

        sys.excepthook = fail
        QTimer.singleShot(200, step)
        rc = app.exec()
        sys.excepthook = sys.__excepthook__
        return rc


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--profiles", action="store_true", help="Switch between synthetic board profiles")
    group.add_argument("--hdmi", action="store_true", help="Check HDMI routing, color and restoration")
    group.add_argument("--library", action="store_true", help="Check saving and locating a firmware reference")
    raise SystemExit(main(**vars(parser.parse_args())))
