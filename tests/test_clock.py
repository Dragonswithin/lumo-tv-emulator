# SPDX-License-Identifier: GPL-2.0-or-later
"""Power transitions, incomplete stops and clock restoration without real processes."""

import os
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from sim import machine, media, profile, sx7_controller as controller


class Processor:
    def __init__(self):
        self.active = True
        self.refuse = ""

    def running(self):
        return self.active

    def request(self, action):
        if self.refuse == action:
            raise ValueError("declined")
        self.active = action == "cont"


class Clocks(unittest.TestCase):
    def setUp(self):
        board = self.board = machine.Machine.__new__(machine.Machine)
        board.display = True
        board.tasks = {"mcu": object()}
        board.clocks = {name: Processor() for name in ("arm", "display", "av")}
        board.link = self.enterContext(media.trial_disk("sx7mcu", profile.MIB))
        board.held = None
        board.power = (0, 0)
        board.started = 0
        board.keypad = SimpleNamespace(mask=0)
        board.remote = SimpleNamespace(ready=True, queue=[])
        self.commands = []

        def acknowledge(fd, pause):
            self.commands.append(pause)
            os.pwrite(fd, int(pause).to_bytes(4, "little"), controller.CLOCK_HELD)
        self.enterContext(patch.object(controller, "hold_clock", side_effect=acknowledge))

    def test_input_and_power_change_block_pause(self):
        b = self.board
        b.keypad.mask = 1
        self.assertFalse(b.can_pause())
        b.keypad.mask = 0
        b.remote.queue.append("ok")
        self.assertFalse(b.can_pause())
        b.remote.queue.clear()
        os.pwrite(b.link, controller.POWER.pack(1, 0), controller.POWER_EVENTS)
        with self.assertRaises(ValueError):
            b.pause()
        self.assertTrue(all(m.running() for m in b.clocks.values()))
        self.assertEqual(self.commands, [])

    def test_partial_stop_rolled_back(self):
        b = self.board
        b.clocks["av"].refuse = "stop"
        with self.assertRaisesRegex(ValueError, "All clocks are running"):
            b.pause()
        self.assertTrue(all(m.running() for m in b.clocks.values()))
        self.assertIsNone(b.held)
        self.assertEqual(self.commands, [])
        b.clocks["av"].refuse = ""
        b.pause()
        self.assertFalse(any(m.running() for m in b.clocks.values()))
        b.resume()
        self.assertEqual(self.commands, [True, False])
        self.assertTrue(all(m.running() for m in b.clocks.values()))

    def test_c52_timeout_releases_all(self):
        b = self.board
        with patch.object(controller, "hold_clock", side_effect=(TimeoutError(), None)) as hold:
            with self.assertRaisesRegex(ValueError, "All clocks are running"):
                b.pause()
            self.assertEqual([c.args[1] for c in hold.call_args_list], [True, False])
        self.assertTrue(all(m.running() for m in b.clocks.values()))

    def test_cold_boot_needs_quiet_standby(self):
        b = self.board
        b.remote.standby = True
        self.assertFalse(b.can_cold_boot())
        with self.assertRaisesRegex(ValueError, "standby"):
            b.cold_boot()
        b.standby = True
        self.assertTrue(b.can_cold_boot())
        b.keypad.mask = 2
        with self.assertRaisesRegex(ValueError, "Release"):
            b.cold_boot()
        b.keypad.mask = 0
        b.remote.queue.append("power")
        self.assertFalse(b.can_cold_boot())
        self.assertEqual(self.commands, [])

    def test_unsupported_cold_speed_leaves_standby_untouched(self):
        b = self.board
        b.standby = b.remote.standby = True
        b.clock_divisor = 2
        for divisor in (0, -1, True, 2.0, "4", 3, 32):
            with self.subTest(divisor=divisor), self.assertRaisesRegex(ValueError, "clock"):
                b.cold_boot(clock_divisor=divisor)
        self.assertEqual(self.commands, [])
        self.assertTrue(b.can_cold_boot())
        self.assertEqual((b.started, b.clock_divisor), (0, 2))

    def test_wake_racing_cold_boot_keeps_controller(self):
        b = self.board
        b.standby = b.remote.standby = True
        wake = (1, 1)
        with (patch.object(controller, "power_events", side_effect=[b.power, wake]),
              patch.object(b, "start_arm") as start, patch.object(media, "erase") as erase):
            with self.assertRaisesRegex(ValueError, "confirm standby"):
                b.cold_boot()
        start.assert_not_called()
        erase.assert_not_called()
        self.assertEqual(self.commands, [True, False])

    def test_failed_rollback_is_fatal(self):
        b = self.board
        b.clocks["display"].refuse = "stop"
        b.clocks["arm"].refuse = "cont"
        with self.assertRaisesRegex(RuntimeError, "restore all clocks"):
            b.pause()
