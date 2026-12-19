# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the public CPU launcher with a tiny, locally assembled test card."""
import argparse
import contextlib
import gzip
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time

from sim import light, machine, sx7_controller as controller, sx7a_cables as cables
from sim import sx7a_keypad as keys, sx7b_display as planes

HERE = Path(__file__).resolve().parent


def create_card(work):
    """Keep only .text. All programs run at fixed locations and need no linker."""

    def build(name, target, source, *flags):
        obj = name + ".o"
        subprocess.run(["clang", f"--target={target}", *flags, "-c", HERE / source, "-o", obj],
                       cwd=work, check=True)
        relocations = subprocess.check_output(["llvm-readelf", "-r", obj], cwd=work, text=True)
        if " R_" in relocations:
            raise ValueError(f"Unexpected relocation in {source}")
        subprocess.run(["llvm-objcopy", "-O", "binary", "-j", ".text", obj, name + ".text"],
                       cwd=work, check=True)

    build("display", "mipsel-none-elf", "sx7a_boot_media.S", "-DDISPLAY")
    build("audio", "mipsel-none-elf", "sx7a_boot_media.S")
    build("boot", "armv7-none-eabi", "sx7a_boot.S")
    code = (work / "boot.text").read_bytes()
    if not 0 < len(code) <= 12 * 512:
        raise ValueError("Test program does not fit the reset handoff")
    card = work / "synthetic.raw"
    with card.open("xb") as stream:
        stream.write(code)
        stream.truncate(machine.CARD_BYTES)
    return card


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


def exercise(board, window):
    from PySide6.QtTest import QTest

    def mailbox():
        return controller.HEADER.unpack(os.pread(board.link, controller.HEADER.size, 0))[-1]

    def cores():
        return struct.unpack("<6I", os.pread(board.ram, 24, 0x10000))

    def wait(condition, stage):
        deadline = time.monotonic() + 10
        while True:
            QTest.qWait(35)
            if board.error or not window.isVisible():
                raise RuntimeError(board.error or "Window closed before the check completed")
            if condition():
                return
            if time.monotonic() > deadline:
                raise RuntimeError(f"Timeout during {stage}, processors {sorted(board.tasks)}, "
                                   f"sign-ins {cores()}, switches {planes.switches(board.video)}")

    def pixel(x, y):
        image = window.panel.grab().toImage()
        width = min(image.width(), image.height() * 16 / 9)
        height = width * 9 / 16
        return image.pixelColor(int(image.width() / 2 + width * (x - .5)),
                                int(image.height() / 2 + height * (y - .5))).name()

    def startup(stage):
        wait(lambda: window.panel.overlay.width() == 480 and window.remote.bridge.remote is not None
             and mailbox()[:3] == b"R\0\0" and cores() == (1, 1, 1, 1, 0x44, 0x41), stage)
        assert controller.clock_ticks(board.link) > 0 and window.status.text() == "Startup layer"
        assert "Plane flips" in window.inputs.probes.text() and "Watchdog" in window.inputs.probes.text()
        gp, pp = struct.unpack("<2I", os.pread(board.ram, 8, 0x10018))
        gpu = planes.graphics_activity(board.video)
        assert (gp, pp) == (3, 1), f"GPU completion bits GP={gp:#x} PP={pp:#x}, {gpu}"
        assert gpu["passes"] == 1 and not gpu["rejected"], gpu
        check_diamond(window.last[1])
        assert pixel(.5, .5) == "#ff8000" and pixel(.475, .45) == "#10202e"
        assert pixel(.45, .5) == "#54e3ba" and pixel(.25, .5) == "#000000"

    def connections():
        return tuple(os.pread(board.video, size, offset) for offset, size in (
            (cables.CABLES, 4), (cables.SOURCES, cables.GENERATORS.size),
            (cables.AUDIO_MODES, cables.AUDIO_GENERATORS.size), (light.LIGHT_INPUT, 4)))

    def press(name, expected):
        page = window.remote.page()
        count = board.remote.transmitted
        clicked = [False]
        script = f"""(() => {{
            const key = document.querySelector('#wheel [data-key={name}]')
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
        wait(lambda: board.remote.transmitted == count + 1, f"IR transmission {name}")
        frame = mailbox()[4:8]
        assert frame == expected, f"C52 received {frame.hex()} for {name}"

    startup("startup plane")
    print("PASS  ARM × 4, display and AV MIPS, C52, Utgard shader draw and startup layer", flush=True)
    QTest.qWait(400)

    press("left", b"\x04\xfb\x47\xb8")
    assert mailbox()[:3] == b"R\0\0" and window.panel.image.isNull()
    assert pixel(.5, .5) == "#ff8000" and pixel(.25, .5) == "#000000"
    press("ok", b"\x04\xfb\x44\xbb")
    wait(lambda: window.panel.image.width() == 1920, "IR command and direct display")
    assert mailbox()[:2] == b"RI"
    assert pixel(.5, .5) == "#ff8000" and pixel(.25, .5) == "#163159"
    print("PASS  Web remote, C52 decoding of Left and OK, direct 4K target with overlay", flush=True)
    QTest.qWait(400)

    window.keys.buttons[keys.INPUT].click()
    wait(lambda: window.panel.overlay.isNull() and planes.switches(board.video)[0] & 3 == 2,
         "keypad and converter display")
    assert mailbox()[:3] == b"RIK"
    assert window.status.text() == "Primary graphics"
    assert [pixel(x, .5) for x in (.2, .5, .8)] == ["#54e3ba", "#65adff", "#ffbc59"]
    assert window.panel.image.pixelColor(0, 0).name() == "#10202e"
    print("PASS  Input contact at C52, GE2D fills and converter scanout", flush=True)
    QTest.qWait(450)
    wait(lambda: not board.keypad.mask, "Input release")

    # Only the uploaded controller drives power. Observe the real processes
    # and the device-facing cable words, independently of the UI state.
    original = board.tasks.copy()
    ticks = controller.clock_ticks(board.link)
    plugs = connections()
    window.keys.buttons[keys.POWER].click()
    wait(lambda: board.standby and not board.keypad.mask, "standby and Power release")
    assert board.power == (1, 0) and board.tasks == {"mcu": original["mcu"]}
    assert all(original[name].poll() is not None for name in ("arm", "display", "av"))
    assert controller.clock_ticks(board.link) > ticks and original["mcu"].poll() is None
    assert cores() == (0,) * 6 and planes.switches(board.video) == (0, 0)
    assert planes.graphics_activity(board.video)["passes"] == 0
    assert window.status.text() == "Standby" and window.last is None and window.panel.screen_off
    assert pixel(.5, .5) == "#000000" and connections() == plugs

    window.keys.buttons[keys.POWER].click()
    startup("wake and redraw")
    assert board.power == (1, 1) and board.tasks["mcu"] is original["mcu"]
    assert all(board.tasks[name] is not original[name] for name in ("arm", "display", "av"))
    assert connections() == plugs and not board.standby and not window.panel.screen_off
    print("PASS  Rear Power, C52 standby, fresh ARM and MIPS start, GPU redraw and retained inputs", flush=True)


def through_picker(lifetime, app, programs, card):
    from PySide6.QtCore import QTimer
    from PySide6.QtTest import QTest
    from sim.board import Bench
    from sim.launcher import CardDialog, Session

    bench = Bench(lifetime.enter_context(contextlib.ExitStack()), level=1234)
    session = Session(lifetime, bench, programs)
    first = session.window
    first.show()
    first.raise_()
    first.activateWindow()
    QTest.qWait(350)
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

    def choose(cancel):
        dialog = app.activeModalWidget()
        try:
            assert isinstance(dialog, CardDialog)
            assert dialog.keep.isChecked() and dialog.speed.currentData() == 2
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

    for cancel in (True, False):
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
    assert board.cables.devices[0] == word == window.inputs.source(0).word
    assert board.cables.audio[0] == audio == window.inputs.source(0).audio.currentData()
    assert light.light_status(board.video)["level"] == 1234
    print("PASS  Cancel, gzip card, clock, HDMI settings and light sensor handoff", flush=True)
    return board, window


def main(programs=machine.PROGRAMS, *, picker=False):
    if not __debug__:
        raise SystemExit("Run with Python assertions enabled")
    if not (programs / "SHA256SUMS").is_file():
        raise SystemExit("Build the emulator first with make fetch and make engines")
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as directory:
        work = Path(directory)
        card = create_card(work)
        if picker:
            packed = work / "bench card.img.gz"
            with card.open("rb") as src, gzip.open(packed, "wb", compresslevel=1) as dest:
                shutil.copyfileobj(src, dest, machine.COPY_CHUNK)
            card.unlink()
            card = packed
        before = card.stat()
        os.environ.update(XDG_CONFIG_HOME=directory, XDG_DATA_HOME=directory, XDG_CACHE_HOME=directory)
        from sim.desktop import Window, application
        app = application()
        with contextlib.ExitStack() as stack:
            if picker:
                board, window = through_picker(stack, app, programs, card)
            else:
                board = machine.Machine(stack, card, programs=programs)
                window = Window(board)
                window.mode.setText("CPU boot check  ·  Synthetic card")
                window.show()
                window.raise_()
                window.activateWindow()
            try:
                exercise(board, window)
            finally:
                window.close()
                app.processEvents()
        assert all(task.poll() is not None for task in board.tasks.values())
        assert os.path.samestat(before, card.stat()) and before.st_mtime_ns == card.stat().st_mtime_ns
        print("PASS  CPU processes stopped and original test card unchanged")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--picker", action="store_true", help="Load a gzip card through the hardware bench")
    main(picker=parser.parse_args().picker)
