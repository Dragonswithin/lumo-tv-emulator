# SPDX-License-Identifier: GPL-2.0-or-later
"""A brief visible bench check. No CPU guest, card, device, network or physical input."""

import contextlib
import os
import sys
import tempfile
import time
import traceback

from sim.board import Bench
from sim import sx7a_signals as signals, sx7b_display as planes


def main():
    with contextlib.ExitStack() as stack:
        tmp = stack.enter_context(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv."))
        os.environ.update(XDG_CONFIG_HOME=tmp, XDG_DATA_HOME=tmp, XDG_CACHE_HOME=tmp)
        from PySide6.QtCore import QTimer, Qt
        from PySide6.QtTest import QTest
        from sim.desktop import application
        from sim.launcher import Session
        app = application()
        board = Bench(stack, level=532)
        window = Session(stack, board).window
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
            window.inputs.route.click()
            while window.current != (5, signals.DEFAULT) or board.remote.transmitted != 2:
                yield
            assert board.last_key == "hdmi5"
            assert not window.panel.pattern.isNull()
            window.keys.hold.pressed.emit()
            yield
            assert board.keypad.mask == window.keys.chord.currentData()
            window.keys.hold.released.emit()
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

        steps = scenario()
        deadline = time.monotonic() + 9

        def step():
            if time.monotonic() > deadline or board.error:
                raise RuntimeError(board.error or f"Desktop timeout at line {steps.gi_frame.f_lineno}, {errors}")
            if next(steps, False) is False:
                window.close()
                app.exit(0)
            else:
                QTimer.singleShot(65, step)

        sys.excepthook = fail
        QTimer.singleShot(200, step)
        rc = app.exec()
        sys.excepthook = sys.__excepthook__
        return rc


if __name__ == "__main__":
    raise SystemExit(main())
