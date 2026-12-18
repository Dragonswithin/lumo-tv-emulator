# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the public CPU launcher with a tiny, locally assembled test card."""
import contextlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time

from sim import machine, sx7_controller as controller, sx7a_keypad as keys, sx7b_display as planes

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

    wait(lambda: window.panel.overlay.width() == 480 and window.remote.bridge.remote is not None,
         "startup plane")
    assert cores() == (1, 1, 1, 1, 0x44, 0x41)
    assert mailbox()[0] == 0x52 and controller.clock_ticks(board.link) > 0
    assert window.status.text() == "Startup layer"
    assert "Plane flips" in window.inputs.probes.text() and "Watchdog" in window.inputs.probes.text()
    assert pixel(.5, .5) == "#54e3ba" and pixel(.25, .5) == "#000000"
    print("PASS  ARM × 4, display and AV MIPS, C52 and centered startup layer", flush=True)
    QTest.qWait(400)

    assert window.remote.bridge.key("ok")
    wait(lambda: board.remote.transmitted == 1 and window.panel.image.width() == 1920,
         "IR edge and direct display")
    assert mailbox()[:2] == b"RI"
    assert pixel(.5, .5) == "#54e3ba" and pixel(.25, .5) == "#163159"
    print("PASS  IR edge at C52, guest mailbox and direct 4K target with overlay", flush=True)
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


def main(programs=machine.PROGRAMS):
    if not __debug__:
        raise SystemExit("Run with Python assertions enabled")
    if not (programs / "SHA256SUMS").is_file():
        raise SystemExit("Build the emulator first with make fetch and make engines")
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as directory:
        work = Path(directory)
        card = create_card(work)
        before = card.stat()
        os.environ.update(XDG_CONFIG_HOME=directory, XDG_DATA_HOME=directory, XDG_CACHE_HOME=directory)
        from sim.desktop import Window, application
        app = application()
        with contextlib.ExitStack() as stack:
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
    main()
