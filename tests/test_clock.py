# SPDX-License-Identifier: GPL-2.0-or-later
"""Power transitions, incomplete stops and clock restoration without real processes."""

import os
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from sim import board_monitor, events, machine, media, profile, sx7_controller as controller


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

    def test_controller_changes_during_main_cleanup(self):
        b = self.board
        b.tasks["arm"] = object()
        b.cpu = Mock()
        b.usb = SimpleNamespace(selected=())
        b.clock_divisor = 1
        os.pwrite(b.link, controller.POWER.pack(1, 1), controller.POWER_EVENTS)

        def clear():
            os.pwrite(b.link, controller.POWER.pack(2, 1), controller.POWER_EVENTS)

        with patch.object(b, "start_arm") as start, patch.object(b, "_clear_main", clear), \
                patch.object(b, "observe", return_value={}), patch.object(machine.board_monitor, "snapshot"):
            b.cycle()
            b.cpu.close.assert_called_once()
            start.assert_not_called()
            self.assertEqual(b.power, (2, 1))
            self.assertTrue(b.standby)

    def test_power_trace_requires_same_transition_and_stable_sequence(self):
        b = self.board
        hz = controller.CLOCK_HZ
        power = (1, 1)
        self.assertIsNone(controller.power_trace(b.link, power))

        def publish(sequence, signal):
            data = controller.POWER_TRACE.pack(sequence, signal, 1, 1, 77 * hz, 79 * hz, 0, 52 * hz)
            os.pwrite(b.link, data, controller.POWER_TRACE_AT)

        publish(3, 2)
        self.assertIsNone(controller.power_trace(b.link, power))
        publish(4, 2)
        self.assertIsNone(controller.power_trace(b.link, (1, 0)))
        raw = os.pread(b.link, controller.POWER_TRACE.size, controller.POWER_TRACE_AT)
        with patch("sim.sx7_controller.os.pread", side_effect=[raw, bytes(4)]):
            self.assertIsNone(controller.power_trace(b.link, power))
        trace = controller.power_trace(b.link, power)
        data = dict(controller=controller.activity(b.link), power=power, watchdog_requests=1,
                    sockets=dict(controller_ticks=80 * hz), power_trace=trace)
        self.assertEqual(trace.edge, "Reset asserted")
        lines = board_monitor.describe("controller", data, ())
        self.assertIn("Request to stop 25.000 s", lines)
        self.assertIn("Stopped at    77.000 s", lines)
        self.assertIn("Restarted at  79.000 s", lines)
        self.assertNotIn("Last request", " ".join(lines))
        self.assertIn("last stop · Reset asserted", events.Changes().controller_events(b.link, data)[0])
        self.assertIsNone(trace.requests)
        offset = controller.POWER_TRACE_AT + controller.POWER_TRACE.size
        for version in (2, 1):
            os.pwrite(b.link, controller.REQUEST_TRACE.pack(version, 0, 3, 0, 42 * hz), offset)
            data["power_trace"] = controller.power_trace(b.link, power)
            lines = board_monitor.describe("controller", data, ())
            if version == 2:
                self.assertIsNone(data["power_trace"].requests)
                self.assertNotIn("Stopped boot", " ".join(lines))
        self.assertIn("Stopped boot  3 watchdog requests", lines)
        self.assertIn("First request 42.000 s", lines)
        self.assertIn("Running boot  0 watchdog requests", lines)
        self.assertEqual(sum(line.startswith("First request") for line in lines), 1)

    def test_latest_stop_wins_over_intermediate_release(self):
        b = self.board
        b.power = (1, 0)
        b.standby = True
        with patch.object(b, "start_arm") as start:
            os.pwrite(b.link, controller.POWER.pack(2, 1), controller.POWER_EVENTS)
            b.cycle()
            start.assert_not_called()
            os.pwrite(b.link, controller.POWER.pack(2, 2), controller.POWER_EVENTS)
            b.cycle()
            b.cycle()
            start.assert_called_once()

    def test_counter_events_repeat_and_rebase(self):
        sample = events.Changes().controller_events
        data = dict(power=(1, 1), watchdog_requests=2)
        self.assertEqual(sample(1, data), ["Main board · stops +1 · releases +1",
                                           "Watchdog request · +2 · total 2"])
        self.assertEqual(sample(1, data), [])
        data["watchdog_requests"] = 3
        self.assertIn("+1", sample(1, data)[0])
        self.assertEqual(sample(2, dict(power=(0, 0), watchdog_requests=0)), [])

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
