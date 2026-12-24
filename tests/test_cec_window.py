# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the HDMI-CEC controls of the window and the command that matches them.

`Playing` of tests/test_guest_commands.py stands in for a TV with processors,
so nothing answers on the CEC wire here. The test reads what the window and
emulator_connect leave for the controller in the link, and writes the report
of a controller itself. Also covers a cold boot, which brings a new
controller, and the hardware bench, which has none.
"""

import os
import struct
import unittest

from tests.test_guest_commands import Playing  # skips without PySide6
from tests.test_window_commands import Desktop

from PySide6.QtCore import Qt
from PySide6.QtTest import QTest

from sim import sx7a_cec as cec
from sim.commands import BUSY, INVALID, NOT_READY
from tests.test_cec import NOBODY, publish


class Devices(Playing):
    def words(self):
        """The devices on the wire, the last button and the last one done, as the controller reads them."""
        return cec.HOST.unpack(os.pread(self.board.link, cec.HOST.size, cec.HOST_AT))

    def setUp(self):
        super().setUp()
        self.ready()
        self.window.show_ports.setChecked(True)
        self.inputs = self.window.inputs

    def test_the_command_is_the_windows(self):
        inputs, row = self.inputs, self.inputs.cec
        self.assertTrue(row.isHidden())
        inputs.plug.setCurrentIndex(inputs.plug.findData(1))
        self.assertTrue(row.isVisible() and row.play.isHidden() and row.standby.isHidden())
        row.kind.setCurrentIndex(cec.SOUND_BAR)
        row.kind.activated.emit(cec.SOUND_BAR)
        self.assertEqual(self.words()[0], cec.SOUND_BAR)
        self.assertTrue(row.play.isHidden() and row.standby.isVisible())
        answer = self.ask("emulator_connect", port="hdmi2", device="plug", cec="playback")
        self.assertEqual((answer["device"], answer["cec"], self.words()[0]), ("plug", "playback", 0x12))
        self.assertEqual(row.kind.currentData(), cec.SOUND_BAR)  # the user still looks at HDMI 1
        self.assertEqual(self.ask("emulator_status")["connections"]["hdmi1"], {"device": "plug", "cec": "sound-bar"})

    def test_a_device_goes_and_comes_with_its_cable(self):
        self.ask("emulator_connect", port="hdmi1", device="plug", cec="sound-bar")
        self.ask("emulator_connect", port="hdmi2", device="moving-pattern", cec="playback")
        self.assertEqual(self.ask("emulator_connect", port="hdmi1", device="none")["cec"], "sound-bar")
        self.assertTrue(self.inputs.cec.isHidden())
        self.assertEqual(self.words()[0], 0x10)
        self.ask("emulator_connect", port="hdmi1", device="test-pattern")
        self.assertEqual(self.words()[0], 0x12)
        self.standby()
        self.ask("emulator_power", action="cold-boot")
        self.assertEqual(self.words(), (0x12, 0, 0))  # in the new controller's link
        self.ask("emulator_connect", port="hdmi1", device="test-pattern", cec="none")
        self.assertEqual(self.words()[0], 0x10)

    def test_buttons_need_a_device_that_can_speak(self):
        row = self.inputs.cec
        self.ask("emulator_connect", port="hdmi2", device="plug", cec="playback")
        play = dict(port="hdmi2", device="plug", cec_action="play")
        self.refused(NOT_READY, "The HDMI-CEC device has no address yet.", "emulator_connect", **play)
        self.inputs.port.setCurrentIndex(1)
        self.assertTrue(row.play.isVisible())
        self.assertFalse(row.play.isEnabled() or row.standby.isEnabled())
        publish(self.board.link, [NOBODY, (cec.PLAYER, 4, cec.ON, 0, 0, 0, 0x2000)])
        self.until(row.play.isEnabled)
        self.ask("emulator_connect", **play)
        self.assertEqual(self.words()[1], 0x111)
        self.refused(BUSY, "has not finished the last request", "emulator_connect", **play)
        os.pwrite(self.board.link, struct.pack("=I", 0x111), cec.HOST_AT + 8)
        QTest.mouseClick(row.standby, Qt.LeftButton)
        self.assertEqual(self.words()[1], 0x212)
        self.assertIn("AI · hdmi2 · plug · CEC play", self.inputs.history.toPlainText())

    def test_a_device_needs_a_place(self):
        self.ask("emulator_connect", port="hdmi1", device="plug", cec="sound-bar")
        for text, wanted in (("belong to an HDMI port", dict(port="component", device="ypbpr-cable", cec="playback")),
                             ("belong to an HDMI port", dict(port="usb1", device="none", cec="playback")),
                             ("something plugged in", dict(port="hdmi2", device="none", cec="playback")),
                             ("hdmi2 has none", dict(port="hdmi2", device="plug", cec_action="standby")),
                             ("hdmi1 has sound-bar", dict(port="hdmi1", device="plug", cec="playback",
                                                          cec_action="play")),
                             ("Only a playback device", dict(port="hdmi1", device="plug", cec_action="play"))):
            self.refused(INVALID, text, "emulator_connect", **wanted)
        self.assertEqual(self.words(), (cec.SOUND_BAR, 0, 0))


class Bench(Desktop):
    def test_the_bench_has_no_controller(self):
        self.ready()
        self.window.show_ports.setChecked(True)
        self.assertTrue(self.window.inputs.cec.isHidden())  # although HDMI 1 has a test pattern
        self.refused(NOT_READY, "The hardware bench has no standby controller", "emulator_connect", port="hdmi1",
                     device="plug", cec="playback")
        self.ask("emulator_connect", port="hdmi1", device="plug", cec="none")


if __name__ == "__main__":
    unittest.main()
