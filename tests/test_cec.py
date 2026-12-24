# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the host's side of the virtual HDMI-CEC devices without a controller.

Covers sim/sx7a_cec.py and its use in sim/sx7a_cables.py and
sim/board_monitor.py: which device is on the wire, what a button press asks
for, and how a report reads. The test writes the reports itself, in the
layout that tests/sx7a_cec.cpp pins. The wire and the devices are tested
there, and the way through the controller in tests/test_controller.py.
"""

import os
import struct
import unittest

from sim import board_monitor, media, profile, sx7a_cables as cables, sx7a_cec as cec
from sim.sx7_controller import CLOCK_HZ, LINK

NOBODY = (0, 15, 0, 0, 0, 0, 0xffff)


def publish(link, devices=(), counts=(), log=(), tag=7, end=None):
    """Write a report as hardware/lumo-cec.h does. Message n is in slot n % 16."""
    rows = [(0, b"", 0, 0)] * cec.LOG
    for n, (seconds, data, accepted) in enumerate(log):
        rows[n % cec.LOG] = (int(seconds * CLOCK_HZ), bytes.fromhex(data), len(bytes.fromhex(data)), accepted)
    devices = [*devices, *[NOBODY] * (cec.SOCKETS - len(devices))]
    fields = [value for row in (*devices, *rows) for value in row]
    split = cec.SOCKETS * 7
    raw = cec.REPORT.pack(tag, *fields[:split], len(log), *counts, *[0] * (7 - len(counts)), *fields[split:],
                          tag if end is None else end)
    os.pwrite(link, raw, cec.REPORT_AT)


class Link(unittest.TestCase):
    def setUp(self):
        self.link = self.fresh()

    def fresh(self):
        return self.enterContext(media.trial_disk(LINK, profile.MIB))

    def words(self, link=None):
        return cec.HOST.unpack(os.pread(self.link if link is None else link, cec.HOST.size, cec.HOST_AT))


class Selection(Link):
    def test_a_device_is_on_the_wire_only_with_its_cable(self):
        plugs = cables.Cables(cec=(cec.SOUND_BAR, cec.PLAYER, 0, 0, cec.PLAYER))
        plugs.publish_cec(self.link)
        self.assertEqual(self.words()[0], 0)
        plugs.devices[0] = plugs.devices[4] = 1
        plugs.publish_cec(self.link)
        self.assertEqual(self.words()[0], 0x10002)
        plugs.devices[0] = 0
        plugs.publish_cec(self.link)
        self.assertEqual(self.words()[0], 0x10000)
        self.assertEqual(plugs.cec[0], cec.SOUND_BAR)  # and it is back with the cable

    def test_another_board_or_controller_gets_the_same_devices(self):
        plugs = cables.Cables((1,) + cables.EMPTY[1:], cec=(cec.SOUND_BAR, 0, 0, 0, 0))
        other = plugs.copy()
        plugs.cec[0] = cec.NONE
        self.assertEqual((other.devices[0], other.cec), (1, [cec.SOUND_BAR, 0, 0, 0, 0]))
        for link in (self.link, self.fresh()):
            other.publish_cec(link)
            self.assertEqual(self.words(link), (cec.SOUND_BAR, 0, 0))

    def test_wrong_selections(self):
        self.assertEqual(cables.Cables().cec, [cec.NONE] * 5)
        for kinds in ((1,) * 4, (1,) * 6, (3, 0, 0, 0, 0), (-1, 0, 0, 0, 0), (True, 0, 0, 0, 0)):
            with self.subTest(kinds), self.assertRaises(ValueError):
                cables.Cables(cec=kinds)


class Buttons(Link):
    def test_each_press_is_a_new_request(self):
        self.assertTrue(cec.press_button(self.link, 1, cec.PLAY))
        self.assertEqual(self.words()[1], 0x111)
        self.assertFalse(cec.press_button(self.link, 1, cec.PLAY))  # not taken yet
        self.assertEqual(self.words()[1], 0x111)
        os.pwrite(self.link, struct.pack("=I", 0x111), cec.HOST_AT + 8)
        self.assertTrue(cec.press_button(self.link, 1, cec.PLAY))
        self.assertEqual(self.words()[1], 0x211)
        os.pwrite(self.link, struct.pack("=2I", 0xffffff11, 0xffffff11), cec.HOST_AT + 4)
        self.assertTrue(cec.press_button(self.link, 4, cec.STANDBY))
        self.assertEqual(self.words()[1], 0x42)
        for socket, action in ((5, cec.PLAY), (-1, cec.PLAY), (0, 0), (0, 3), (True, cec.PLAY)):
            with self.subTest(socket=socket, action=action), self.assertRaises(ValueError):
                cec.press_button(self.link, socket, action)


class Reports(Link):
    def report(self, *args, **fields):
        publish(self.link, *args, **fields)
        return self.read()

    def read(self):
        return cables.Cables().status(None, None, False, self.link)["cec"]

    def page(self):
        return board_monitor.describe("cec", {"sockets": {"cables": {"cec": self.read()}}}, ())

    def test_nothing_before_the_controller_runs(self):
        self.assertIsNone(self.read())
        self.assertEqual(self.page(), ["Waiting for the controller"])
        self.assertIsNone(self.report(tag=7, end=6))  # still being written
        self.assertNotIn("cec", cables.Cables().status(None, None, False))
        self.report()
        self.assertEqual(self.page()[0], "No CEC device connected")

    def test_devices_and_messages_by_name(self):
        self.report(devices=[(cec.SOUND_BAR, 5, cec.ON | cec.SYSTEM_AUDIO | cec.ARC | cec.MUTED, 22, 0x43, 1, 0x1000),
                             (cec.PLAYER, 4, cec.ON | cec.ACTIVE, 0, 0, 0, 0x2000),
                             (cec.PLAYER, 15, cec.ON, 0, 0, 0, 0xffff),
                             (cec.PLAYER, 15, 0, 0, 0, 0, 0x4000)],
                    counts=(1200, 2, 3, 4, 5, 6),
                    log=[(9.5, "5f 84 10 00 05", 1), (10, "05 c3", 1), (10.0205, "50 c0", 1), (10.1, "05 c1", 1),
                         (11, "05 44 25", 1), (12, "40 00 c3 00", 1), (13, "0f 80 10 00 20 00", 1),
                         (14, "05 71", 0), (14.5, "50 7a 96", 1), (15, "4f 82 20 00", 1), (16, "04 33 01", 1)])
        text = self.page()
        self.assertEqual(text[:6], ["HDMI 1 · Sound bar", "Address 5 · 1.0.0.0 · On", "System audio  On",
                                    "ARC           On", "Volume        22 · muted", "Last key      Mute"])
        self.assertEqual(text[7:10], ["HDMI 2 · Playback device", "Address 4 · 2.0.0.0 · On", "Active source Yes"])
        self.assertIn("Waiting for hot plug", text)
        self.assertIn("4.0.0.0 · no logical address yet", text)
        self.assertNotIn("HDMI 5 · ", "\n".join(text))
        start = text.index("Wire")
        self.assertEqual(text[start + 1:start + 7],
                         ["Messages      11", "Polls         1,200", "Unanswered    2", "Errors        3",
                          "Lost / again  4 / 5", "Given up      6"])
        self.assertEqual(text[-11:], [
            "9.500 5→all Report Physical Address 1.0.0.0", "10.000 TV→5 Request ARC Initiation",
            "10.021 5→TV Initiate ARC", "10.100 TV→5 Report ARC Initiated",
            "11.000 TV→5 User Control Pressed · Number",  # never which digit
            "12.000 4→TV Feature Abort · Request ARC Initiation", "13.000 TV→all Routing Change 2.0.0.0",
            "14.000 TV→5 Give Audio Status · refused", "14.500 5→TV Report Audio Status · 22 muted",
            "15.000 4→all Active Source 2.0.0.0", "16.000 TV→4 Message 0x33"])

    def test_the_log_keeps_the_newest_messages_in_order(self):
        report = self.report(log=[(n, f"04 {n:02x}", 1) for n in range(20)])
        self.assertEqual([message.data[1] for message in report.log], list(range(4, 20)))

    def test_short_messages_have_no_operand_to_show(self):
        for code in range(256):
            for tail in ("", " 00", " 00 01", " ff ff ff ff ff"):
                message = cec.Message(0, bytes.fromhex(f"04 {code:02x}{tail}"), True)
                self.assertIn("TV→4 ", cec.describe(message))


if __name__ == "__main__":
    unittest.main()
