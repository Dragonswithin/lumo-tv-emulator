# SPDX-License-Identifier: GPL-2.0-or-later
"""Check an assistant's commands on a TV with processors, without starting one.

`Guest` is the real sim/machine.py with its real standby, wake, cold boot
and card code. Only the processes are missing: nothing is executed, and this
test plays the part of the always-on controller. So these checks cover the
commands and the window, not what TV firmware does with a key. Power, speed,
USB, long holds, saved cards and the last boot are compared with the
window's own controls where there is one. The optical output's report and
frames are made up here in place of the AV core.
"""

import contextlib
from dataclasses import replace
import os
import struct
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from tests.test_window_commands import Desktop  # skips without PySide6

from PySide6.QtCore import Qt
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QFileDialog

from sim import board_counters, board_monitor, commands, core_speed, launcher, light, machine, optical, profile
from sim import sx7_controller as controller
from sim import sx7a_cables as cables, sx7a_keypad as contacts, sx7a_remote as infrared
from sim.commands import BUSY, FAILED, FORBIDDEN, INVALID, NOT_READY
from tests.test_clock import Processor

SMALL = replace(profile.DEFAULT, regions=(("user", 3 * machine.COPY_CHUNK),))


class Clock(Processor):
    def poll_blocks(self):
        return None


class Guest(machine.Machine):
    """A TV whose processors exist only on paper."""

    silent = False  # The controller stops answering the remote.
    speedup = 1  # its clock against real time

    def start_arm(self, *, cold_link=None):
        self.card_io = None
        self.usb.prepare(self.video)
        self.tasks["arm"] = self.process()
        self.clocks = {name: Clock() for name in self.clocks}
        self.clocks["arm"].active = cold_link is None
        self.standby = False
        self.ticked = time.monotonic()

    def start_media(self):
        self.tasks.update(display=self.process(), av=self.process())
        self.display = True

    @staticmethod
    def process():
        return SimpleNamespace(stdout=SimpleNamespace(read=lambda size: b""), poll=lambda: None)

    def advance(self, ns):
        self.tasks.setdefault("mcu", self.process())
        now = time.monotonic()
        ticks = controller.clock_ticks(self.link) + int((now - self.ticked) * self.speedup * controller.CLOCK_HZ)
        self.ticked = now
        os.pwrite(self.link, struct.pack("=Q", ticks), controller.CLOCK_TICKS)
        if "arm" in self.tasks and not self.display:
            self.start_media()
        request, complete = infrared.state(self.link)
        if request != complete and not self.silent:
            os.pwrite(self.link, struct.pack("=I", request), infrared.IR_OFFSET + 4)
            if request & 255 == infrared.COMMANDS["power"][0]:
                stops, starts = controller.power_events(self.link)
                off = stops == starts
                os.pwrite(self.link, controller.POWER.pack(stops + off, starts + (not off)), controller.POWER_EVENTS)
        super().advance(ns)


def acknowledge(link, pause):
    os.pwrite(link, struct.pack("=I", int(pause)), controller.CLOCK_HELD)


class Playing(Desktop):
    def setUp(self):
        self.enterContext(patch.object(profile, "MODELS", profile.registry(SMALL)))
        self.enterContext(patch.object(machine, "engines", lambda folder: {}))
        self.enterContext(patch.object(machine.decoder, "build", lambda: None))
        self.enterContext(patch.object(controller, "hold_clock", acknowledge))
        super().setUp()

    def board_for(self, stack):
        card = self.home / "source.img"
        if not card.exists():
            card.write_bytes(b"boot" + bytes(SMALL.card_bytes - 4))
        return Guest(stack, card, model=SMALL, programs=self.home, level=512)

    def standby(self):
        self.ready()
        self.assertEqual(self.ask("emulator_power", action="standby")["confirmed"], True)


class Reading(Playing):
    def test_decoder_load_in_the_last_boot(self):
        self.ready()
        report = board_counters.DecoderActivity
        values = report(**dict.fromkeys(report._fields, 0))._replace(
            av_clock=True, blocks_s=1000000, bus_mb_s=300, requests=4, completed=3, pending=1,
            ready=2, rated=3, over_period=1, input_bytes=7168, remaining_bytes=2048,
            reference_bytes=1382400, output_bytes=4147200, bus_ns=23000000, scan_ns=6000000,
            shared_mb_s=1000, graphics_bytes_s=820000000, graphics_ns=3000000)
        raw = board_counters.AVD_REPORT.pack(2, b"AVT1", *values)
        os.pwrite(self.board.video, raw, board_counters.AVD_OFFSET)
        os.pwrite(self.board.video, struct.pack("<2Q", 8294400, 24883200), 0x6350)
        topics = self.ask("emulator_read_board", topics=["media", "gpu"])["topics"]
        self.assertIn("GPU writes     8,294,400 B", topics["gpu"])
        self.assertIn("2D traffic     24,883,200 B estimated", topics["gpu"])
        live = topics["media"]
        self.assertIn("AV virtual clock", live)
        self.assertIn("Shared bus    1,000 MB/s", live)
        self.assertIn("Graphics load 820.00 MB/s", live)
        self.assertIn("Added delay   3.000 ms from graphics", live)
        self.assertIn("Left in ring  2,048 B at last picture", live)
        self.assertIn("Over one source frame period  1 of 3", live)
        self.standby()
        self.assertIsNone(board_counters.decoder_activity(self.board.video))
        previous = self.ask("emulator_read_board", topics=["media"], boot="last-boot")
        saved = previous["topics"]["media"]
        # The saved report also starts with the time of the last shutdown.
        self.assertEqual(saved[saved.index("Display MIPS"):], live)

    def test_status_of_a_card(self):
        self.ready()
        answer = self.ask("emulator_status")
        self.assertEqual((answer["runs"], answer["state"], answer["clock_divisor"], answer["last_boot"]),
                         ("card", "on", 1, False))
        self.assertEqual(answer["network"], {"choice": "offline", "adapters": {}})
        self.assertEqual(sorted(answer["processors"]), ["arm", "av", "display", "mcu"])
        self.assertEqual([answer["connections"][port] for port in commands.USB_PORTS], [{"device": "none"}] * 2)
        self.assertEqual(answer["light"], {"attached": True, "level": 512, "measured": None})
        self.board.demo = True
        self.assertEqual(self.ask("emulator_status")["runs"], "CPU demo")

    def test_every_board_topic_and_the_last_boot(self):
        self.ready()
        for topic in board_monitor.TOPICS:
            lines = self.ask("emulator_read_board", topics=[topic])["topics"][topic]
            self.assertTrue(lines and all(isinstance(line, str) for line in lines), topic)
        answer = self.ask("emulator_read_board", topics=["layers", "rejections"])["topics"]
        self.assertEqual((answer["layers"]["primary"], answer["layers"]["flips"]),
                         (False, {"primary": 0, "overlay": 0}))
        self.assertEqual(answer["rejections"],
                         {"amplifier": 0, "light": 0, "gpu": {}, "blits": 0, "panel": 0, "unanswered_i2c": []})
        self.standby()
        answer = self.ask("emulator_read_board", topics=["overview", "display"], boot="last-boot")
        inputs = self.window.inputs
        inputs.previous.setChecked(True)
        for topic, lines in answer["topics"].items():
            inputs.topic.setCurrentIndex(inputs.topic.findData(topic))
            self.assertEqual("\n".join(lines), inputs.probes.text())
        self.refused(INVALID, "layers describes the running TV only", "emulator_read_board", topics=["layers"],
                     boot="last-boot")


class Power(Playing):
    def test_standby_wake_and_cold_boot(self):
        self.standby()
        self.assertEqual((set(self.board.tasks), self.ask("emulator_status")["state"]), ({"mcu"}, "standby"))
        self.refused(NOT_READY, "in standby", "emulator_capture")
        self.assertEqual(self.ask("emulator_power", action="wake")["confirmed"], True)
        self.assertTrue(self.ask("emulator_wait", condition="on")["met"])
        self.refused(NOT_READY, "A cold boot needs standby", "emulator_power", action="cold-boot")

    def test_cold_boot_is_the_menus(self):
        for divisor in (None, 4):
            seen = []
            for by_hand in (True, False):
                self.open()
                self.standby()
                old = self.board.link
                speeds = {action.data(): action for action in self.window.speeds.actions()}
                self.until(self.window.cold_boot.isEnabled)
                if by_hand:
                    speeds.get(divisor, self.window.cold_boot).trigger()
                else:
                    self.ask("emulator_power", action="cold-boot", **({"clock_divisor": divisor} if divisor else {}))
                self.assertNotEqual(self.board.link, old)
                # The entry starts with the guest's own time, which runs on while the host is busy.
                _, _, entry = self.window.inputs.history.toPlainText().splitlines()[-1].partition("s  ")
                self.assertTrue(entry)
                seen.append((self.board.clock_divisor, self.board.standby, self.window.mode.text(), entry))
            with self.subTest(divisor):
                self.assertEqual(*seen)
                self.assertEqual(seen[0][0], divisor or 1)
        self.assertEqual(self.ask("emulator_status")["clock_divisor"], 4)
        self.assertIn("AI · Cold boot", self.window.inputs.history.toPlainText())

    def test_cores_keep_their_speed(self):
        self.ready()
        self.assertEqual(self.ask("emulator_status")["cores"], "full")
        self.assertEqual(self.ask("emulator_power", action="cores", cores="tv")["cores"], "tv")
        self.assertTrue(self.window.paced.isChecked())
        self.assertIn("TV's ARM speed", self.window.mode.text())
        self.assertIsNotNone(core_speed.read(self.board.video))
        self.standby()
        self.ask("emulator_power", action="wake")
        self.assertIsNotNone(core_speed.read(self.board.video))
        self.window.paced.trigger()
        self.assertIsNone(core_speed.read(self.board.video))
        self.assertEqual(self.ask("emulator_status")["cores"], "full")
        for wrong in ({"action": "cores"}, {"action": "standby", "cores": "tv"}):
            self.refused(INVALID, "The action cores needs the value cores", "emulator_power", **wrong)

    def test_a_failed_cold_boot_leaves_standby(self):
        self.standby()
        with patch.object(Guest, "start_arm", side_effect=OSError("no memory")):
            self.refused(NOT_READY, "The previous controller resumed. no memory", "emulator_power", action="cold-boot")
        self.assertTrue(self.board.standby and not self.board.error)
        self.assertEqual(self.ask("emulator_power", action="wake")["confirmed"], True)

    def test_a_paused_tv_waits_for_the_user(self):
        self.ready()
        self.until(self.board.can_pause)
        self.window.toggle_pause()
        self.assertEqual(self.ask("emulator_status")["state"], "paused")
        self.refused(NOT_READY, "The user can resume it under Session.", "emulator_press_keys", keys=["ok"])
        self.refused(NOT_READY, "paused", "emulator_wait", condition="on")
        self.window.toggle_pause()
        self.ready()
        self.assertEqual(self.ask("emulator_press_keys", keys=["ok"])["transmitted"], 1)

    def test_a_silent_receiver_is_not_asked_twice(self):
        self.ready()
        self.board.silent = True
        number = self.send("emulator_press_keys", keys=["ok", "down"])
        self.until(lambda: self.board.tx.request)
        self.board.started -= 9 * 10**9  # The transmitter gives up after eight TV seconds.
        message = self.answer(number)
        self.assertEqual(message["error"]["code"], FAILED)
        self.assertIn("0 of 2 keys were transmitted. ok was not confirmed.", message["error"]["message"])
        self.assertIn("The key may have arrived.", message["error"]["message"])
        request, complete = infrared.state(self.board.link)
        self.assertEqual((request >> 8) - (complete >> 8), 1)


class Buttons(Playing):
    def test_a_long_input_hold_needs_the_users_word(self):
        self.ready()
        for buttons, seconds in ((["input", "volume-down"], 11), (["input"], 5)):
            self.refused(FORBIDDEN, "Ask the user, then send confirm_reset true.", "emulator_hold_buttons",
                         buttons=buttons, seconds=seconds)
        self.assertEqual(self.board.keypad.mask, 0)
        self.assertEqual(self.ask("emulator_hold_buttons", buttons=["input"], seconds=.3)["held_seconds"], .3)
        self.board.speedup = 30
        answer = self.ask("emulator_hold_buttons", buttons=["input", "volume-down"], seconds=11, confirm_reset=True)
        self.assertGreaterEqual(answer["held_seconds"], 11)
        self.board.demo = True  # The demo has no setup to lose.
        self.assertGreaterEqual(self.ask("emulator_hold_buttons", buttons=["input"], seconds=6)["held_seconds"], 6)

    def test_a_chord_closes_the_same_contacts(self):
        self.until(lambda: self.window.keys.live)
        keys, seen = self.window.keys, []
        self.enterContext(patch.object(controller, "keypad", lambda link, mask: seen.append(mask)))
        keys.chord.setCurrentIndex(keys.chord.findData(contacts.INPUT | contacts.UP))
        QTest.mousePress(keys.hold, Qt.LeftButton)
        self.until(lambda: self.board.keypad.status()["held_ms"] > 200)
        QTest.mouseRelease(keys.hold, Qt.LeftButton)
        self.until(lambda: not self.board.keypad.mask)
        by_hand, seen[:] = seen[:], []
        self.ask("emulator_hold_buttons", buttons=["input", "volume-up"], seconds=.2)
        self.assertEqual(seen, by_hand)
        self.assertEqual(seen, [contacts.INPUT | contacts.UP, 0])

    def test_a_stalled_controller_does_not_hold_forever(self):
        self.ready()
        self.board.speedup = 0
        start = time.monotonic()
        faster = SimpleNamespace(monotonic=lambda: start + (time.monotonic() - start) * 60)
        self.enterContext(patch("sim.command_changes.time", faster))
        self.refused(FAILED, "counted only 0.0 seconds. The buttons are released.", "emulator_hold_buttons",
                     buttons=["volume-up"], seconds=1)
        self.assertEqual(self.board.keypad.mask, 0)


class Devices(Playing):
    def test_usb_is_the_windows(self):
        self.ready()
        control = self.window.inputs.usb_controls[1]
        control.setCurrentIndex(control.findData("sample"))
        control.activated.emit(control.currentIndex())
        self.assertEqual(self.board.usb.selected, ["empty", "sample"])
        answer = self.ask("emulator_connect", port="usb1", device="sample-drive")
        self.assertEqual((answer["device"], self.board.usb.selected), ("sample-drive", ["sample", "sample"]))
        self.assertEqual(self.window.inputs.usb_controls[0].currentData(), "sample")
        self.ask("emulator_connect", port="usb2", device="none")
        self.assertEqual((self.board.usb.selected, control.currentData()), (["sample", "empty"], "empty"))
        self.refused(INVALID, "usb1 accepts none, sample-drive.", "emulator_connect", port="usb1",
                     device="update-drive")
        with patch.object(self.board.usb, "set_port", side_effect=OSError(5, "Input/output error", "/private/path")):
            message = self.answer(self.send("emulator_connect", port="usb1", device="none"))
        self.assertEqual(message["error"]["code"], FAILED)
        self.assertEqual(message["error"]["message"], "The TV's USB port did not take the change. Input/output error")
        self.assertEqual(self.window.inputs.usb_controls[0].currentData(), "sample")

    def test_optical_output(self):
        def send(frames):
            os.pwrite(self.board.video, b"\x72\xf8\x1f\x4e" * frames, optical.RING)
            os.pwrite(self.board.video, optical.LAYOUT.pack(48000, frames, 0, 0, 0x16, 0x8600, 0, 0, 0, 0x60260040, 0,
                                                            48000, 1, 1, 14336, 1536, 0, 0, 0, 0, 0, 0), optical.PAGE)

        self.ready()
        inputs = self.window.inputs
        inputs.port.setCurrentIndex(cables.OPTICAL)
        send(10)
        self.assertIn("Receiver      Disconnected",
                      self.ask("emulator_read_board", topics=["optical"])["topics"]["optical"])
        self.assertEqual((inputs.info.text(), inputs.recorder.isHidden()),
                         ("Connect the receiver to see what the TV sends.", True))
        self.ask("emulator_connect", port="optical-out", device="optical-receiver")
        self.until(lambda: "Optical receiver" in inputs.history.toPlainText())
        with patch.object(QFileDialog, "getSaveFileName", return_value=(str(self.saves / "out.wav"), "")):
            inputs.recorder.click()
        self.until(lambda: inputs.recording.player)
        send(490)
        self.assertEqual(inputs.info.text(), "Receiving: AC-3 · 48 kHz\n448 kbit/s")
        topics = self.ask("emulator_read_board", topics=["optical", "limits"])["topics"]
        self.assertEqual(topics["optical"][:2], ["Receiver      Connected", "Signal        AC-3 · 48 kHz"])
        self.assertIn("No analog stream", topics["limits"])
        self.assertNotIn("Optical out", topics["limits"])
        os.pwrite(self.board.video, struct.pack("<I", 0x30), optical.PAGE + 12)
        self.until(lambda: inputs.info.text() == "No signal. Muted by the TV.")
        self.ask("emulator_connect", port="optical-out", device="none")
        self.until(lambda: not inputs.recorder.isChecked())
        self.assertTrue(inputs.recorder.isHidden())
        self.assertEqual((self.saves / "out.wav").stat().st_size, 44 + 480 * 4)
        self.assertEqual([line.partition("s  ")[2] for line in inputs.history.toPlainText().splitlines()
                          if "s  Optical" in line], [
            "Optical out · Optical receiver", "Optical out · AC-3 · 48 kHz", "Optical output · recording to out.wav",
            "Optical out · No signal", "Optical output · 0.0 s recorded in out.wav", "Optical out · Disconnected"])

    def test_the_sensor_stays_where_it_is(self):
        self.ready()
        self.assertEqual(self.ask("emulator_set_light", level=77)["level"], 77)
        self.assertEqual((light.light_status(self.board.video)["level"], self.window.inputs.slider.value()), (77, 77))
        self.refused(NOT_READY, "only on the hardware bench", "emulator_set_light", attached=False)


class Cards(Playing):
    def by_hand(self, name):
        path = str(self.saves / name)
        with patch.object(QFileDialog, "getSaveFileName", return_value=(path, "Raw card (*.img *.raw *.bin)")), \
                patch.object(launcher, "card_saved") as note:
            self.until(lambda: self.window.save_card.isEnabled())
            self.window.save_card.trigger()
        note.assert_called_once()

    def test_saved_card_is_the_menus(self):
        self.ready()
        self.refused(NOT_READY, "Saving the card needs standby.", "emulator_save", what="card", file="card.img")
        os.pwrite(self.board.card, b"edit", 4)
        self.standby()
        self.by_hand("menu.img")
        answer = self.ask("emulator_save", what="card", file="tool.img")
        data = (self.saves / "tool.img").read_bytes()
        self.assertEqual((answer["bytes"], data[:12]), (SMALL.card_bytes, b"bootedit" + bytes(4)))
        self.assertEqual(data, (self.saves / "menu.img").read_bytes())
        self.refused(INVALID, "tool.img exists already.", "emulator_save", what="card", file="tool.img")
        self.refused(INVALID, "file must end in .img or", "emulator_save", what="card", file="tool.png")
        self.assertTrue(self.window.timer.isActive())
        self.assertLess(self.ask("emulator_save", what="card", file="small.img.gz")["bytes"], 1 << 20)
        self.assertEqual((self.home / "source.img").read_bytes()[:8], b"boot" + bytes(4))

    def interrupted(self, during):
        """Save block by block and do something after the first one."""
        self.standby()
        self.begun = False
        real = self.board.save_card

        def slowly(target, *, progress):
            def report(done, total):
                if done == machine.COPY_CHUNK:
                    self.begun = True
                    during()
                    self.run_for(.1)  # long enough for the window to hear of it
                progress(done, total)
            real(target, progress=report)
        self.enterContext(patch.object(machine, "_clone", return_value=False))
        self.enterContext(patch.object(self.board, "save_card", slowly))
        return self.send("emulator_save", what="card", file="card.img")

    def test_a_cancelled_save_leaves_nothing(self):
        number = self.interrupted(lambda: self.link.cancel(number))
        self.until(lambda: self.begun and not self.session.access.assistant.jobs)
        self.assertEqual((self.link.receive(), list(self.saves.iterdir())), ([], []))
        self.assertTrue(self.window.timer.isActive())
        self.assertEqual(self.ask("emulator_status")["state"], "standby")

    def test_the_user_can_cancel_a_save(self):
        def press_cancel():
            meter = self.window.findChild(launcher.QProgressDialog)
            meter.cancel()
        message = self.answer(self.interrupted(press_cancel))
        self.assertEqual(message["error"],
                         {"code": FAILED, "message": "The user cancelled the save. No file was written."})
        self.assertEqual(list(self.saves.iterdir()), [])

    def test_other_changes_wait_and_reads_do_not(self):
        other = []

        def ask():
            other.extend((self.send("emulator_status"), self.send("emulator_press_keys", keys=["power"])))
        number = self.interrupted(ask)
        got = {}
        self.until(lambda: got.update(self.link.receive()) or number in got)
        self.assertEqual(got[other[0]]["result"]["state"], "standby")
        self.assertEqual(got[other[1]]["error"]["code"], BUSY)
        self.assertEqual(got[number]["result"]["bytes"], SMALL.card_bytes)


if __name__ == "__main__":
    unittest.main()
