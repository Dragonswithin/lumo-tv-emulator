# SPDX-License-Identifier: GPL-2.0-or-later
"""Check an assistant's commands on the real window with the hardware bench.

Covers sim/command_reads.py, sim/command_changes.py and sim/access_menu.py
through a real connection, and compares commands with the controls of the
window that do the same. Qt runs on its offscreen platform. The remote's
web page is left out, but its Bridge is the real one. TVs with processors
are in tests/test_guest_commands.py.
"""

import base64
import contextlib
import json
import os
from pathlib import Path
import socket
import time
import unittest
from unittest.mock import patch

try:
    from PySide6.QtCore import QEvent, QEventLoop, QSettings, Qt
    from PySide6.QtGui import QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMessageBox, QWidget
except ImportError as exc:
    raise unittest.SkipTest(f"The window needs PySide6. {exc}") from exc

from sim import access, access_menu, command_reads, commands, desktop, light, sx7a_keypad as contacts
from sim.board import Bench
from sim.commands import BUSY, FAILED, FORBIDDEN, INVALID, NOT_READY
from sim.launcher import Session
from sim.sx7a_web import Bridge, WebRemote
from tests.test_access import Runtime


def application():
    if app := QApplication.instance():
        return app
    with patch.dict(os.environ, QT_QPA_PLATFORM="offscreen"):
        return desktop.application()


class Handset(QWidget):
    """The remote without its web page. The page's buttons call the same Bridge."""

    update_state = WebRemote.update_state

    def __init__(self, parent):
        super().__init__(parent)
        self.bridge = Bridge(self, parent.board.model, demo=parent.board.demo)


class Desktop(Runtime):
    """One open window that allows control, and one client."""

    level = "control"

    def setUp(self):
        super().setUp()
        self.app = application()
        self.enterContext(patch.object(desktop, "WebRemote", Handset))
        # In place of the user's settings, which a test must neither read nor change.
        self.settings = self.home / "settings.ini"
        self.enterContext(patch.object(access_menu, "settings", self.stored))
        self.addCleanup(lambda: self.assertIsNone(QApplication.activeModalWidget() or QApplication.activePopupWidget()))
        self.saves = self.home / "saves"
        self.saves.mkdir()
        self.number = 0
        self.open()

    def stored(self):
        return QSettings(str(self.settings), QSettings.IniFormat)

    def board_for(self, stack):
        return Bench(stack)

    def open(self):
        """Start over with a fresh TV in a fresh window."""
        stack = self.enterContext(contextlib.ExitStack())
        self.session = Session(stack, self.board_for(stack.enter_context(contextlib.ExitStack())),
                               save_folder=access.SaveFolder(self.saves))
        self.addCleanup(lambda session=self.session: session.window.close())
        self.window.show()
        if self.level:
            self.session.access.choose(self.level)
        self.link = access.Link("Test")
        self.addCleanup(self.link.close)

    @property
    def window(self):
        return self.session.window

    @property
    def board(self):
        return self.session.window.board

    def until(self, condition, seconds=10):
        limit = time.monotonic() + seconds
        while not (result := condition()):
            self.assertLess(time.monotonic(), limit, "Nothing happened in time.")
            self.app.processEvents(QEventLoop.AllEvents, 5)
            self.app.sendPostedEvents(None, QEvent.DeferredDelete)  # as app.exec() would
            time.sleep(.001)
        return result

    def run_for(self, seconds):
        limit = time.monotonic() + seconds
        self.until(lambda: time.monotonic() >= limit)

    def send(self, name, /, **arguments):
        self.number += 1
        self.link.call(self.number, name, arguments)
        return self.number

    def answer(self, number):
        got = {}
        self.until(lambda: got.update(self.link.receive()) or number in got)
        return got[number]

    def ask(self, name, /, **arguments):
        message = self.answer(self.send(name, **arguments))
        self.assertIn("result", message, message)
        return message["result"]

    def refused(self, code, text, name, /, **arguments):
        message = self.answer(self.send(name, **arguments))
        self.assertEqual(message.get("error", {}).get("code"), code, message)
        self.assertIn(text, message["error"]["message"])

    def ready(self):
        self.until(lambda: self.window.remote.bridge.state["ready"])

    def state(self):
        """What a control can change on the board."""
        board = self.board
        sensor = light.light_status(board.video)
        return dict(devices=list(board.cables.devices), audio=list(board.cables.audio), moving=board.monitor.moving,
                    light=sensor and sensor["level"], standby=board.standby, screen_off=board.screen_off,
                    contacts=board.keypad.mask, port=board.port, key=board.last_key)

    def settled(self):
        return not (self.board.remote.queue or self.window.keys.mask or self.board.keypad.mask)

    def same(self, *steps):
        """Use the window's controls on one TV and the matching commands on another. Both have to
        be in the same state after every step. A step is a function, a command and its input."""
        runs = []
        for by_hand in (True, False):
            self.open()
            self.ready()
            states = [self.state()]
            for control, command, arguments in steps:
                control() if by_hand else self.ask(command, **arguments)
                self.until(self.settled)
                self.run_for(.05)
                states.append(self.state())
            runs.append(states)
        for step, before, control, command in zip(steps, runs[0], runs[0][1:], runs[1][1:], strict=False):
            with self.subTest(step[1], **step[2]):
                self.assertEqual(control, command)
                self.assertNotEqual(control, before, "nothing changed")


class Reading(Desktop):
    level = "read"

    def test_status(self):
        self.ready()
        answer = self.ask("emulator_status")
        self.assertEqual((answer["tv"], answer["runs"], answer["state"], answer["clock_divisor"]),
                         ("VIZIO M60-D1", "hardware bench", "on", 1))
        self.assertEqual((answer["changes_allowed"], answer["save_folder"]), (False, True))
        self.assertEqual(answer["network"], {"choice": "offline"})
        self.assertEqual(answer["light"], {"attached": False})
        self.assertEqual(list(answer["connections"]), list(commands.SOCKETS))
        self.assertEqual({key: answer["connections"]["hdmi1"][key] for key in ("device", *commands.SIGNAL)},
                         dict(device="test-pattern", resolution="1920x1080p", refresh=60, color="rgb", aspect="16:9",
                              audio="off"))
        self.assertNotIn(str(self.saves), json.dumps(answer))

    def test_board_readings_are_the_windows_own(self):
        self.ready()
        answer = self.ask("emulator_read_board", topics=["overview", "layers", "rejections", "events"])
        self.assertEqual(answer["boot"], "live")
        self.assertEqual(answer["topics"]["overview"][0].split()[0], "ADC")
        self.assertEqual(answer["topics"]["rejections"], {"amplifier": 0, "light": 0})
        self.assertEqual(answer["topics"]["events"], self.window.inputs.history.toPlainText().splitlines())
        self.until(lambda: self.window.current)
        self.assertEqual(self.ask("emulator_read_board", topics=["layers"])["topics"]["layers"],
                         {"shown": "HDMI 1 · Signal locked", "source": "hdmi1"})
        self.refused(NOT_READY, "bench has no network readings. It offers overview, capture, amp, limits, layers,",
                     "emulator_read_board", topics=["network"])
        self.refused(NOT_READY, "No earlier boot was kept", "emulator_read_board", topics=["overview"],
                     boot="last-boot")

    def capture(self, **arguments):
        message = self.answer(self.send("emulator_capture", **arguments))
        self.assertIn("image", message, message)
        image = QImage.fromData(base64.b64decode(message["image"]))
        self.assertEqual((image.width(), image.height()), (message["result"]["width"], message["result"]["height"]))
        return message, image.convertToFormat(QImage.Format_RGB32)

    def test_capture_is_the_picture_and_nothing_else(self):
        self.until(lambda: self.window.current)
        source = self.window.panel.pattern.convertToFormat(QImage.Format_RGB32)
        message, image = self.capture()
        self.assertEqual((message["image_type"], image.width(), image.height()), ("image/png", 1920, 1080))
        self.assertTrue(image == source)
        self.window.native.setChecked(True)  # The user's view of single pixels is not the TV's picture.
        self.assertTrue(self.capture()[1] == source)
        self.assertEqual(self.capture(width=640)[1].height(), 360)
        with patch.object(command_reads, "PNG_BYTES", 100):
            self.assertEqual(self.capture(width=320)[0]["image_type"], "image/jpeg")

    def test_capture_needs_a_picture(self):
        self.window.remote.bridge.key("hdmi2")
        self.until(lambda: self.board.port == 1 and not self.window.current)
        self.refused(NOT_READY, "The TV shows no picture. The window says: ", "emulator_capture")
        self.until(lambda: self.window.panel.slate and self.window.panel.slate[0] == "No signal")
        self.refused(NOT_READY, "The window says: No signal.", "emulator_capture")
        for name, text in (("screen_off", "turned its screen off"), ("standby", "in standby")):
            setattr(self.board, name, True)
            self.refused(NOT_READY, text, "emulator_capture")

    def test_wait(self):
        self.assertTrue(self.ask("emulator_wait", condition="on")["met"])
        self.assertTrue(self.ask("emulator_wait", condition="hdmi", port="hdmi1")["met"])
        picture = self.ask("emulator_wait", condition="still-picture", seconds=5)
        self.assertTrue(picture["met"])
        self.assertGreaterEqual(picture["waited_seconds"], .9)
        number = self.send("emulator_wait", condition="new-picture", after=picture["picture"])
        self.run_for(.1)
        self.assertEqual(self.link.receive(), [])
        self.window.inputs.connect_port(0, 0)
        self.assertGreater(self.answer(number)["result"]["picture"], picture["picture"])
        answer = self.ask("emulator_wait", condition="standby", seconds=1)
        self.assertEqual((answer["met"], answer["state"]), (False, "on"))
        self.assertGreaterEqual(answer["waited_seconds"], 1)
        self.refused(INVALID, "after belongs to new-picture", "emulator_wait", condition="on", after=1)
        self.refused(INVALID, "larger than the current picture number", "emulator_wait", condition="new-picture",
                     after=10**9)

    def test_reading_never_changes_the_tv(self):
        self.ready()
        before = self.state()
        for name, arguments in (("emulator_press_keys", {"keys": ["power"]}), ("emulator_power", {"action": "standby"}),
                                ("emulator_hold_buttons", {"buttons": ["power"], "seconds": 1}),
                                ("emulator_connect", {"port": "hdmi1", "device": "none"}),
                                ("emulator_set_light", {"attached": True}),
                                ("emulator_save", {"what": "picture", "file": "a.png"})):
            self.refused(FORBIDDEN, "Read and control", name, **arguments)
        self.assertEqual((self.state(), list(self.saves.iterdir())), (before, []))


class Changing(Desktop):
    def click(self, name):
        self.assertTrue(self.window.remote.bridge.key(name))

    def pick(self, box, data):
        box.setCurrentIndex(box.findData(data))
        box.activated.emit(box.currentIndex())

    def heard(self):
        """The names of the keys as they reach the TV from now on."""
        seen, real = [], self.board.action
        self.enterContext(patch.object(self.board, "action", lambda name: seen.append(name) or real(name)))
        return seen

    def test_remote_keys(self):
        self.same((lambda: self.click("volumeup"), "emulator_press_keys", {"keys": ["volume-up"]}),
                  (lambda: self.click("hdmi3"), "emulator_press_keys", {"keys": ["hdmi3"]}),
                  (lambda: self.click("power"), "emulator_power", {"action": "standby"}))
        answer = self.ask("emulator_power", action="standby")
        self.assertEqual((answer["pressed"], answer["confirmed"], answer["state"]), (False, True, "standby"))

    def test_standby_and_wake_without_a_pause(self):
        self.ready()
        for action in ("standby", "wake", "standby"):
            if action == "standby":
                self.assertTrue(self.ask("emulator_wait", condition="on")["met"])
            answer = self.ask("emulator_power", action=action)
            self.assertEqual((answer["pressed"], answer["confirmed"]), (True, True))
            self.assertEqual(self.board.standby, action == "standby")

    def test_keys_in_order_and_typed_text(self):
        self.ready()
        seen = self.heard()
        self.assertEqual(self.ask("emulator_press_keys", keys=["down", "ok", "volume-down"])["transmitted"], 3)
        self.assertEqual(seen, ["down", "ok", "volumedown"])
        self.assertEqual(self.ask("emulator_press_keys", text="Hi 5")["transmitted"], 4)
        self.assertEqual(len(seen), 7)
        self.refused(INVALID, "Give either keys or text.", "emulator_press_keys")
        self.refused(INVALID, "Give either keys or text.", "emulator_press_keys", keys=["ok"], text="a")
        self.refused(INVALID, "printable ASCII characters, not 'é'", "emulator_press_keys", text="é")
        events = self.window.inputs.history.toPlainText()
        self.assertIn("AI · 3 remote keys", events)
        self.assertIn("AI · 4 typed characters", events)
        self.assertNotIn("Hi 5", events)

    def test_keys_that_cannot_wake(self):
        self.ready()
        self.ask("emulator_power", action="standby")
        self.refused(NOT_READY, "0 of 2 keys were transmitted. mute was not confirmed. This key does not wake the TV",
                     "emulator_press_keys", keys=["mute", "power"])
        self.assertTrue(self.board.standby)

    def test_an_answer_after_keys_leads_to_the_new_picture(self):
        self.until(lambda: self.window.current)
        answer = self.ask("emulator_press_keys", keys=["hdmi2"])
        self.run_for(.2)  # The change is over before anybody waits for it.
        self.assertTrue(self.ask("emulator_wait", condition="new-picture", after=answer["picture"], seconds=1)["met"])

    def test_tv_buttons(self):
        def tap(mask):
            button = self.window.keys.buttons[mask]
            QTest.mousePress(button, Qt.LeftButton)
            self.run_for(.25)
            QTest.mouseRelease(button, Qt.LeftButton)

        self.same((lambda: tap(contacts.INPUT), "emulator_hold_buttons", {"buttons": ["input"], "seconds": .2}),
                  (lambda: tap(contacts.POWER), "emulator_hold_buttons", {"buttons": ["power"], "seconds": .2}))

    def test_hold_is_timed_and_released(self):
        self.ready()
        number = self.send("emulator_hold_buttons", buttons=["input", "volume-down"], seconds=.8)
        self.until(lambda: self.board.keypad.mask)
        self.assertEqual(self.board.keypad.mask, contacts.INPUT | contacts.DOWN)
        self.assertGreaterEqual(self.answer(number)["result"]["held_seconds"], .8)
        self.assertEqual(self.board.keypad.mask, 0)
        # Without the board's own limit for a lost window, only the command can let go.
        self.enterContext(patch.object(contacts, "LOST_SECONDS", 60))
        for end in (lambda number: self.link.cancel(number), lambda number: self.link.close()):
            number = self.send("emulator_hold_buttons", buttons=["volume-up"], seconds=15)
            self.until(lambda: self.board.keypad.mask)
            end(number)
            self.until(lambda: not self.board.keypad.mask)

    def test_the_users_buttons_win(self):
        self.ready()
        self.until(lambda: self.window.isActiveWindow())
        number = self.send("emulator_hold_buttons", buttons=["volume-up"], seconds=15)
        self.until(lambda: self.board.keypad.mask)
        QTest.mousePress(self.window.keys.buttons[contacts.DOWN], Qt.LeftButton)
        message = self.answer(number)
        self.assertEqual(message["error"]["code"], FAILED)
        self.assertIn("the user pressed another button", message["error"]["message"])
        self.assertEqual(self.board.keypad.mask, contacts.DOWN)
        self.refused(BUSY, "Somebody is pressing the TV's buttons.", "emulator_hold_buttons", buttons=["power"],
                     seconds=1)
        QTest.mouseRelease(self.window.keys.buttons[contacts.DOWN], Qt.LeftButton)

    def plug(self, port, kind, **signal):
        inputs = self.window.inputs
        inputs.port.setCurrentIndex(port)
        inputs.plug.setCurrentIndex(inputs.plug.findData(kind))
        source = inputs.source(port) if signal else None
        for name, value in signal.items():
            self.pick(getattr(source, name), value)

    def test_cables_and_patterns(self):
        steps = [(lambda: self.plug(1, 1), dict(port="hdmi2", device="plug")),
                 (lambda: self.plug(0, 0), dict(port="hdmi1", device="none")),
                 (lambda: self.plug(3, 3), dict(port="hdmi4", device="moving-pattern")),
                 (lambda: self.plug(3, 2), dict(port="hdmi4", device="test-pattern")),
                 (lambda: self.plug(5, 2), dict(port="component", device="composite-cable")),
                 (lambda: self.plug(8, 1), dict(port="optical-out", device="optical-receiver")),
                 (lambda: self.plug(1, 2, size="1280 × 720p", audio=2),
                  dict(port="hdmi2", device="test-pattern", resolution="1280x720p", audio=commands.AUDIO[2]))]
        self.same(*((control, "emulator_connect", values) for control, values in steps))
        self.assertEqual(self.window.inputs.port.currentIndex(), 0)  # a command leaves the user's own view alone

    def test_a_pattern_keeps_what_was_not_asked_for(self):
        self.ready()
        first = self.ask("emulator_connect", port="hdmi3", device="test-pattern", resolution="3840x2160p", refresh=30,
                         color="ycbcr-422")
        self.assertEqual((first["resolution"], first["refresh"], first["color"], first["audio"]),
                         ("3840x2160p", 30, "ycbcr-422", "off"))
        second = self.ask("emulator_connect", port="hdmi3", device="moving-pattern", refresh=60)
        self.assertEqual((second["device"], second["resolution"], second["refresh"]),
                         ("moving-pattern", "3840x2160p", 60))
        self.refused(INVALID, "hdmi3 has no signal with refresh 61. It offers 59.94, 60, 50", "emulator_connect",
                     port="hdmi3", device="test-pattern", refresh=61)
        self.refused(INVALID, "component accepts none, ypbpr-cable, composite-cable.", "emulator_connect",
                     port="component", device="plug")
        self.refused(INVALID, "describe a pattern", "emulator_connect", port="hdmi1", device="plug", refresh=60)
        self.refused(NOT_READY, "The hardware bench has no usb1.", "emulator_connect", port="usb1",
                     device="sample-drive")
        self.assertEqual(self.board.cables.devices[0], self.window.inputs.source(0).word)

    def test_light(self):
        def turn(attached, level):
            self.window.inputs.sensor.setCurrentIndex(attached)
            self.window.inputs.slider.setValue(level)

        self.same((lambda: turn(1, 99), "emulator_set_light", {"attached": True, "level": 99}),
                  (lambda: turn(1, 4095), "emulator_set_light", {"level": 4095}),
                  (lambda: turn(0, 4095), "emulator_set_light", {"attached": False}))
        self.ask("emulator_set_light", attached=True)
        self.assertEqual(self.ask("emulator_set_light", attached=False)["level"], None)
        self.refused(NOT_READY, "No light sensor is attached.", "emulator_set_light", level=5)
        self.refused(INVALID, "Give level, attached or both.", "emulator_set_light")

    def test_save_a_picture(self):
        self.until(lambda: self.window.current)
        answer = self.ask("emulator_save", what="picture", file="first.png")
        path = self.saves / "first.png"
        self.assertEqual((answer["saved"], answer["bytes"]), (str(path), path.stat().st_size))
        self.assertTrue(QImage(str(path)).convertToFormat(QImage.Format_RGB32)
                        == self.window.panel.pattern.convertToFormat(QImage.Format_RGB32))
        written = path.read_bytes()
        self.refused(INVALID, "Existing files are never replaced.", "emulator_save", what="picture", file="first.png")
        self.refused(INVALID, "a plain name without a folder", "emulator_save", what="picture", file="../first.png")
        self.refused(INVALID, "file must end in .png", "emulator_save", what="picture", file="first.img")
        self.refused(NOT_READY, "The hardware bench has no card.", "emulator_save", what="card", file="card.img")
        self.session.access.assistant.folder = None
        self.refused(NOT_READY, "--save-folder", "emulator_save", what="picture", file="second.png")
        self.assertEqual(([p.name for p in self.saves.iterdir()], path.read_bytes()), (["first.png"], written))

    def test_a_bench_has_nothing_to_boot(self):
        self.refused(NOT_READY, "no processors to restart", "emulator_power", action="cold-boot")
        self.refused(NOT_READY, "no ARM cores", "emulator_power", action="cores", cores="tv")
        self.refused(INVALID, "clock_divisor belongs to cold-boot", "emulator_power", action="standby", clock_divisor=2)


class Together(Desktop):
    """The user and an assistant in one window."""

    def test_waits_for_the_users_dialogs_and_checks(self):
        self.ready()
        box = QMessageBox(self.window)
        box.setModal(True)
        box.show()
        self.refused(BUSY, "a dialog or menu open", "emulator_press_keys", keys=["ok"])
        self.assertIn("connections", self.ask("emulator_status"))
        box.close()
        self.window.toggle_check()
        self.assertEqual(self.ask("emulator_status")["state"], "checking")
        self.refused(BUSY, "An HDMI check is running", "emulator_connect", port="hdmi1", device="none")
        self.window.toggle_check()
        self.assertEqual(self.ask("emulator_press_keys", keys=["ok"])["transmitted"], 1)

    def test_never_cuts_off_what_the_user_types(self):
        self.ready()
        bridge, remote = self.window.remote.bridge, self.board.remote
        self.assertTrue(bridge.edit("text"))
        self.refused(BUSY, "The user is typing", "emulator_press_keys", text="mine")
        self.refused(BUSY, "The user is typing", "emulator_press_keys", keys=["down"])
        self.until(lambda: remote.transmitted == 4)
        number = self.send("emulator_press_keys", keys=["down", "ok"])
        self.until(lambda: remote.queue)
        self.assertTrue(bridge.edit("ab"))
        self.assertEqual(self.answer(number)["result"]["transmitted"], 2)
        self.assertEqual((remote.transmitted, self.board.last_key), (8, "ok"))

    def test_a_stopped_tv(self):
        self.window.fail(RuntimeError("av stopped with exit status 1"))
        answer = self.ask("emulator_status")
        self.assertEqual((answer["state"], answer["error"]), ("stopped", "av stopped with exit status 1"))
        self.refused(NOT_READY, "The TV has stopped: av stopped", "emulator_press_keys", keys=["ok"])
        self.refused(NOT_READY, "av stopped", "emulator_wait", condition="on")
        self.refused(NOT_READY, "The window says: Emulation stopped.", "emulator_capture")

    def test_another_tv_model_or_card_ends_what_was_running(self):
        self.ready()
        number = self.send("emulator_hold_buttons", buttons=["volume-up"], seconds=15)
        self.until(lambda: self.board.keypad.mask)
        stack = contextlib.ExitStack()
        self.session._replace(Bench(stack))
        self.assertEqual(self.answer(number)["error"]["code"], "changed")
        self.refused("changed", "Read emulator_status first.", "emulator_press_keys", keys=["ok"])
        self.ask("emulator_status")
        self.ready()
        self.assertEqual(self.ask("emulator_press_keys", keys=["ok"])["transmitted"], 1)
        self.assertEqual(self.board.keypad.mask, 0)

    def test_the_switch_shows_and_ends_access(self):
        button = self.window.access
        self.window.resize(1480, 800)
        self.assertEqual((button.text(), button.property("on")), ("AI on", True))
        self.ask("emulator_status")
        self.until(lambda: button.text() == "AI connected")
        self.assertIn("Test can read and control this TV.", button.toolTip())
        self.assertEqual(button.people.text(), "Test connected")
        self.window.resize(800, 700)
        self.assertEqual(button.text(), "")
        button.levels["read"].trigger()
        self.assertIn("Test can read what this TV does.", button.toolTip())
        self.refused(FORBIDDEN, "reading only", "emulator_press_keys", keys=["ok"])
        button.levels["off"].trigger()
        self.until(lambda: not self.link.receive() and self.link.channel is None)
        self.window.resize(1480, 800)
        self.assertEqual((button.text(), button.property("on"), button.people.text()),
                         ("AI access", False, "No assistant connected"))
        self.assertFalse(self.session.access.timer.isActive())
        self.assertEqual(list(self.folder.iterdir()), [])
        self.assertTrue(self.window.isVisible() and not self.board.error)

    def test_no_private_folder_for_a_socket(self):
        self.session.access.choose("off")
        with patch.dict(os.environ, XDG_RUNTIME_DIR=""), patch.object(QMessageBox, "warning") as warning:
            self.window.access.levels["read"].trigger()
        self.assertIn("XDG_RUNTIME_DIR", warning.call_args.args[2])
        self.assertTrue(self.window.access.levels["off"].isChecked())
        self.assertEqual(self.session.access.assistant.level, "off")
        self.assertEqual(access_menu.kept(), "off")


class NextStart(Desktop):
    """What the app allows when it starts again. Nothing is chosen here before a test does."""

    level = None

    def start(self):
        """Close the window and start the app again, as sim/__main__.py does."""
        self.session.window.close()
        self.session.access.close()
        self.open()
        self.session.access.restore()

    def test_the_choice_is_kept_until_the_user_changes_it(self):
        self.start()
        self.assertEqual((self.session.access.assistant.level, list(self.home.glob("*/*.sock"))), ("off", []))
        self.window.access.levels["read"].trigger()
        self.start()
        self.assertTrue(self.window.access.levels["read"].isChecked())
        self.window.resize(1480, 800)
        self.assertEqual(self.window.access.text(), "AI on")
        self.ask("emulator_status")
        self.refused(FORBIDDEN, "reading only", "emulator_press_keys", keys=["ok"])
        self.window.access.levels["off"].trigger()
        self.start()
        self.assertEqual((self.session.access.assistant.level, list(self.folder.iterdir())), ("off", []))

    def test_a_session_of_its_own_neither_uses_nor_changes_it(self):
        access_menu.keep("read")
        near, far = socket.socketpair()
        self.session.access.start_private(access.Channel(near, access.REQUEST_BYTES), "control")
        self.addCleanup(far.close)
        self.assertEqual((self.session.access.assistant.level, list(self.home.glob("*/*.sock"))), ("control", []))
        self.assertEqual(access_menu.kept(), "read")

    def test_a_damaged_setting_allows_nothing(self):
        for text in ("access=everything", "access=read, control", "access=", "access=@Invalid()"):
            with self.subTest(text):
                self.settings.write_text(f"[assistant]\n{text}\n")
                self.assertEqual(access_menu.kept(), "off")

    def test_a_choice_that_cannot_be_saved_is_not_silent(self):
        self.settings = Path("/dev/null/settings.ini")
        with patch.object(QMessageBox, "warning") as warning:
            self.window.access.levels["read"].trigger()
        self.assertIn("could not be saved", warning.call_args.args[2])
        self.assertEqual(self.session.access.assistant.level, "read")


if __name__ == "__main__":
    unittest.main()
