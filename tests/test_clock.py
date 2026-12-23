# SPDX-License-Identifier: GPL-2.0-or-later
"""Power transitions, incomplete stops and clock restoration without real processes.

The first half writes controller reports as hardware/lumo-power.h does and
checks how the event list and the board monitor word them, also across
restarts between two polls. The second half pauses, resumes and cold-boots a
sim/machine.py board whose processors are stand-ins that can refuse.
"""

import os
import struct
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from sim import board_counters, board_monitor, events, machine, media, profile
from sim import sx7_controller as controller, sx7a_timing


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

    def test_event_stamp_follows_controller_stalls_and_cold_boot(self):
        b = self.board
        b.elapsed_ns = 118_500_000_000
        self.assertEqual(events.timestamp(b), "Start")
        ticks = 215 * controller.CLOCK_HZ // 4
        os.pwrite(b.link, struct.pack("=Q", ticks), controller.CLOCK_TICKS)
        self.assertEqual(events.timestamp(b), "C52 53.750s")
        b.elapsed_ns += 2_000_000_000
        self.assertEqual(events.timestamp(b), "C52 53.750s")
        b.link = self.enterContext(media.trial_disk("sx7mcu", profile.MIB))
        self.assertEqual(events.timestamp(b), "Start")
        b.driver = True
        self.assertEqual(events.timestamp(b), "120.5s")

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

    def test_watchdog_intervals_separate_boots_and_require_publication(self):
        link = self.board.link
        hz = controller.CLOCK_HZ
        trace = controller.POWER_TRACE.pack(8, 2, 1, 1, 62 * hz, 65 * hz, 98 * hz, 0)
        requests = controller.REQUEST_TRACE.pack(1, 1, 0, 98 * hz, 0)
        periods = (1, 40, 40, 68 * hz, 68 * hz, 2, 40, 60, hz, 2 * hz)
        data = dict(controller=controller.activity(link), power=(1, 1), watchdog_requests=1,
                    sockets=dict(controller_ticks=100 * hz))
        for version in (0, 2, 1):
            extended = controller.INTERVAL_TRACE.pack(version, *periods)
            raw = trace + requests + extended
            os.pwrite(link, raw, controller.POWER_TRACE_AT)
            result = controller.power_trace(link, (1, 1))
            self.assertEqual(result.requests.current, 1)
            if version != 1:
                self.assertIsNone(result.stopped_intervals)
                self.assertIsNone(result.running_intervals)
        data["power_trace"] = result
        lines = board_monitor.describe("controller", data, ())
        self.assertIn("Last other    60 s at 2.000 s", lines)
        self.assertIn("60 s to stop    60.000 s", lines)
        self.assertIn("40 s to 25 s    30.000 s", lines)
        self.assertNotIn("expired", " ".join(lines))
        # A stop and a release can both arrive in one host poll.
        video = self.enterContext(media.trial_disk("sx7video", profile.MIB))
        data["timing"] = sx7a_timing.read(video)
        live = board_monitor.describe("startup", data, ())
        saved = board_monitor.describe("startup", data, (), stopped_divisor=2)
        self.assertIn("25 s requests 1", live)
        self.assertIn("25 s requests 0", saved)
        self.assertIn("40 s to 25 s    30.000 s", live)
        self.assertNotIn("60 s to stop    60.000 s", live)
        self.assertIn("60 s to stop    60.000 s", saved)
        self.assertIn("Reset asserted at 62.000 s", saved)
        self.assertNotIn("40 s to 25 s    30.000 s", saved)
        self.assertFalse(result.startup_reset)  # Last interval was 60 s.
        with patch("sim.sx7_controller.os.pread", side_effect=[raw, bytes(4)]):
            self.assertIsNone(controller.power_trace(link, (1, 1)))
        with patch("sim.sx7_controller.os.pread", side_effect=[raw[:-1], raw[:4]]):
            result = controller.power_trace(link, (1, 1))
            self.assertIsNone(result.stopped_intervals)
            self.assertEqual(result.requests.current, 1)

    def test_clock_lag_separates_two_boots_and_outlives_catchup(self):
        link = self.board.link
        hz = controller.CLOCK_HZ
        header = controller.POWER_TRACE.pack(12, 2, 1, 1, 64 * hz, 67 * hz, 0, 0)
        rest = bytes(controller.REQUEST_TRACE.size + controller.INTERVAL_TRACE.size)
        video = self.enterContext(media.trial_disk("sx7video", profile.MIB))
        data = dict(timing=sx7a_timing.read(video), power=(1, 1), controller=controller.activity(link),
                    sockets=dict(controller_ticks=100 * hz), watchdog_requests=0)
        for version, now, peak in ((0, 0, 0), (2, 1, 2), (1, 3, 2), (1, 0, 125)):
            raw = header + rest + controller.PACING.pack(version, now, peak, 22753)
            os.pwrite(link, raw, controller.POWER_TRACE_AT)
            trace = controller.power_trace(link, (1, 1))
            self.assertEqual(trace.stopped_at, 64 * hz)
            if version != 1 or now > peak:
                self.assertIsNone(trace.pacing)
        self.assertEqual(trace.pacing, controller.Pacing(0, 125, 22753))
        data["power_trace"] = trace
        live = board_monitor.describe("startup", data, ())
        saved = board_monitor.describe("startup", data, (), stopped_divisor=1)
        self.assertIn("C52 lag       0.000 s", live)
        self.assertIn("Peak lag      0.125 s", live)
        self.assertNotIn("Peak lag      22.753 s", live)
        self.assertIn("Peak lag      22.753 s", saved)
        self.assertNotIn("Peak lag      0.125 s", saved)
        self.assertIn("C52 lag       0.000 s", board_monitor.describe("controller", data, ()))
        held = board_monitor.describe("controller", data, (), stopped_divisor=1)
        self.assertIn("Peak lag      22.753 s", held)
        self.assertNotIn("C52 lag       0.000 s", held)
        with patch.object(controller.os, "pread", side_effect=[raw[:-1], header[:4]]):
            self.assertIsNone(controller.power_trace(link, (1, 1)).pacing)
        self.assertNotIn("Board delay", " ".join(live))
        for extra in (controller.DELAY.pack(2, 10, 20), controller.DELAY.pack(1, 10, 20)[:-1]):
            with patch.object(controller.os, "pread", side_effect=[raw + extra, header[:4]]):
                self.assertEqual(controller.power_trace(link, (1, 1)).pacing, trace.pacing)
        os.pwrite(link, raw + controller.DELAY.pack(1, 44, 22751), controller.POWER_TRACE_AT)
        data["power_trace"] = controller.power_trace(link, (1, 1))
        for topic in ("startup", "controller"):
            live = board_monitor.describe(topic, data, ())
            saved = board_monitor.describe(topic, data, (), stopped_divisor=1)
            self.assertIn("Board delay   0.044 s", live)
            self.assertIn("Board delay   22.751 s", saved)
            self.assertNotIn("Board delay   0.044 s", saved)

    def test_startup_reset_note_only_for_a_matching_stopped_boot(self):
        hz = controller.CLOCK_HZ
        video = self.enterContext(media.trial_disk("sx7video", profile.MIB))
        data = dict(timing=sx7a_timing.read(video), power=(1, 1), watchdog_requests=1)
        req = controller.RequestTrace(1, 0, 77 * hz, 0)
        period = controller.Intervals(1, 40, 40, 15 * hz, 15 * hz)
        trace = controller.PowerTrace(2, 55 * hz, 58 * hz, 77 * hz, 0, req, None, period)
        data["power_trace"] = trace
        self.assertTrue(trace.startup_reset)
        for change in (dict(signal=1), dict(requests=None), dict(stopped_intervals=None),
                       dict(requests=req._replace(stopped=1)), dict(stopped_at=14 * hz)):
            self.assertFalse(trace._replace(**change).startup_reset)
        for speed in (None, 1, 2, 4, 16):
            lines = board_monitor.describe("startup", data, (), stopped_divisor=speed)
            self.assertEqual("before any 25 s" in lines[0], speed is not None)
            self.assertEqual("1/4×" in " ".join(lines), speed in (1, 2))
        events_for = events.Changes().controller_events
        self.assertIn("Startup timing → Last boot", events_for(1, data)[0])
        self.assertEqual(events_for(1, data), [])

    def test_first_observations_repeat_across_a_restart_between_polls(self):
        b = self.board
        b.tasks.update(arm=True, av=True, display=True)
        b.last_boot = None
        video = self.enterContext(media.trial_disk("sx7video", profile.MIB))
        data = dict(power=(0, 0), watchdog_requests=1, timing=sx7a_timing.read(video),
                    panel=board_counters.panel_activity(video, b.link), missing_i2c=(), usb_reads=(),
                    graphics=dict(flips=(1, 1), passes=1, rejected={}),
                    sockets=dict(controller_ticks=100, screen_off=False, light=None, amplifier=None,
                                 cables=dict(active=5, devices=(0, 0, 0, 0, 2, 1))))
        changes = events.Changes()
        first = changes.sample(b, data)
        self.assertIn("C52 clock active", first)
        self.assertFalse(changes.sample(b, data))
        b.last_boot = object()
        data.update(power=(1, 1))
        again = changes.sample(b, data)
        for message in ("ARM started", "Primary flip", "Overlay flip", "First GPU draw", "HDMI 5 active"):
            self.assertIn(message, first)
            self.assertIn(message, again)
        self.assertIn("Main board · stops +1 · releases +1", again)
        self.assertNotIn("C52 clock active", again)
        self.assertNotIn("cable state only", " ".join(again))
        self.assertFalse(changes.sample(b, data))

    def test_last_boot_does_not_use_the_watchdog_trace_from_a_later_stop(self):
        b = self.board
        b.cpu = Mock()
        b.usb = SimpleNamespace(selected=())
        b.clock_divisor = 1
        hz = controller.CLOCK_HZ
        video = self.enterContext(media.trial_disk("sx7video", profile.MIB))
        os.pwrite(video, sx7a_timing.STARTUP.pack(b"FST1", 1, 123, hz), sx7a_timing.STARTUP_AT)
        req = controller.RequestTrace(0, 0, 0, 0)
        other = controller.Intervals(1, 40, 40, 15 * hz, 15 * hz)
        trace = controller.PowerTrace(2, 55 * hz, 58 * hz, 0, 0, req, None, other)
        data = dict(timing=sx7a_timing.read(video), power_trace=trace, watchdog_requests=0,
                    controller=controller.activity(b.link), sockets=dict(controller_ticks=60 * hz))
        topics = {name: board_monitor.TOPICS[name] for name in ("startup", "controller")}

        def stopped(previous, count):
            b.power = (previous, previous)
            b.tasks["arm"] = object()
            b.standby = False
            data["power"] = (count, count)
            os.pwrite(b.link, controller.POWER.pack(*data["power"]), controller.POWER_EVENTS)
            with patch.object(b, "start_arm"), patch.object(b, "_clear_main"), \
                    patch.object(b, "observe", return_value=data), \
                    patch.dict(board_monitor.TOPICS, topics, clear=True):
                b.cycle()
            return {key: " ".join(lines) for key, lines in b.last_boot.topics.items()}

        # One stop and release before a poll still has a matching snapshot,
        # including a wrap of the controller's 32-bit counter.
        for previous, count in ((0, 1), (0xffffffff, 0)):
            saved = stopped(previous, count)
            self.assertEqual(b.last_boot.stop_seconds, 55)
            self.assertIn("before any 25 s", saved["startup"])
            self.assertIn("55.000", saved["controller"])
        saved = stopped(0, 2)
        self.assertIsNone(b.last_boot.stop_seconds)
        self.assertIn("Primary flip", saved["startup"])
        self.assertIn("60.00 s", saved["controller"])
        for section in saved.values():
            self.assertNotIn("before any 25 s", section)
            self.assertNotIn("55.000", section)
            self.assertIn("2 stops", section)
            self.assertIn("No matching watchdog times", section)
        self.assertIs(data["power_trace"], trace)
        message, = events.Changes().controller_events(b.link, data)
        self.assertIn("stops +2", message)
        self.assertNotIn("Last boot", message)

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
