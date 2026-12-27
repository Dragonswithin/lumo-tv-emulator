# SPDX-License-Identifier: GPL-2.0-or-later
"""In-process, synthetic hardware checks. No guest or wall-clock waits."""

from contextlib import ExitStack
from dataclasses import replace
import gzip
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from sim.board import Bench, cables, ir, keys, light, signals
from sim import board_monitor, engines, events, machine, media, profile, sx7_controller as controller, sx7a_handset as handset


class Devices(unittest.TestCase):
    def setUp(self):
        self.board = Bench(self.enterContext(ExitStack()), level=1200)
        self.ms = 0

    def step(self, duration=800):
        for _ in range(0, duration, 20):
            self.ms += 20
            self.board.advance(self.ms * 1_000_000)
        return self.board.observe()["sockets"]["cables"]

    def test_receiver_and_converter(self):
        board = self.board
        self.assertNotIn("active", self.step(100))
        board.cables.connect(board.video, cables.audio_packet(0, 9))
        first = self.step()
        self.assertEqual(first["active"], 1)
        self.assertEqual(first["route"], "main")
        self.assertTrue(first["avi"]["valid"])
        self.assertTrue(first["audio"]["valid"])
        self.assertEqual(first["audio"]["rate"], 48000)
        self.assertEqual(len(board.monitor.read(0, signals.DEFAULT)), 1920 * 1080 * 4)
        board.cables.connect(board.video, cables.packet(4, signals.DEFAULT))
        self.assertTrue(board.remote.submit("hdmi5"))
        self.assertNotIn("active", self.step(1000))
        last = self.step(2000)  # the receiver of HDMI 5 needs 2.6 s, FRCX_LOCK_NS
        self.assertEqual(last["active"], 5)
        self.assertEqual(last["route"], "converter")
        self.assertEqual(board.remote.transmitted, 1)
        self.assertEqual(board.values[2], 68)
        self.assertIsNone(board.monitor.read(0, signals.DEFAULT))
        board.cables.connect(board.video, cables.packet(4, 0))
        self.assertNotIn("active", board.observe()["sockets"]["cables"])
        self.assertTrue(self.step(80)["released"][4])

    def test_motion_follows_receiver_edges_without_new_lock(self):
        board = self.board
        monitor = board.monitor
        self.step()
        original = monitor.read(0, signals.DEFAULT)
        lock, key, _, picture = monitor.status()
        self.assertEqual(picture, 0)
        monitor.motion(4, True)
        self.step(100)
        self.assertEqual(monitor.read(0, signals.DEFAULT), original)
        monitor.motion(0, True)
        for delay in (20, 80, 20, 1200, 5000):
            wire = self.step(delay)
            status = monitor.status()
            self.assertEqual(status[:2], (lock, key))
            self.assertEqual(status[3], wire["cadence"]["edges"])
            self.assertGreater(status[3], picture)
            picture = status[3]
            moving = monitor.read(0, signals.DEFAULT, expected=status)
            self.assertNotEqual(moving, original)
            self.assertEqual(signals.pattern_sampling(moving, signals.TIMINGS[16]), "4:4:4")
            board.advance(self.ms * 1_000_000)
            self.assertEqual(monitor.status(), status)
        monitor.motion(0, False)
        self.step(20)
        self.assertIsNone(monitor.read(0, signals.DEFAULT, expected=status))
        self.assertEqual(monitor.read(0, signals.DEFAULT), original)
        self.assertEqual(monitor.status()[0], lock)
        board.cables.connect(board.video, cables.packet(4, signals.DEFAULT))
        self.assertTrue(board.remote.submit("hdmi5"))
        wire = self.step(1000)
        self.assertEqual(monitor.status()[3], wire["converter"]["cadence"]["edges"])
        self.assertNotEqual(monitor.read(4, signals.DEFAULT), original)
        board.cables.connect(board.video, cables.packet(4, 1))
        self.step(20)
        self.assertEqual(monitor.status()[0], 0)
        self.assertEqual(monitor.status()[3], 0)
        self.assertIsNone(monitor.read(4, signals.DEFAULT))

    def test_motion_interlaced_and_torn_publications(self):
        board = self.board
        monitor = board.monitor
        for invalid in (-1, 5, 0.1, False):
            with self.assertRaises(ValueError):
                monitor.motion(invalid, True)
        word = signals.Signal(signals.TIMINGS[5], True).word
        board.cables.connect(board.video, cables.packet(0, word))
        monitor.motion(0, True)
        self.step()
        for _ in range(8):
            wire = self.step(20)
            self.assertEqual(monitor.status()[3], (wire["cadence"]["edges"] + 1) // 2)
        old = monitor.status()
        os.pwrite(monitor.fd, (old[2] + 1).to_bytes(4, "little"), 8)
        self.assertIsNone(monitor.status())
        self.assertIsNone(monitor.read(0, word))
        with patch.object(monitor, "status", side_effect=[old, None]):
            self.assertIsNone(monitor.read(0, word, expected=old))
        with patch.object(monitor, "status", side_effect=[old, None]):
            self.assertIsNone(monitor.read(0, word, expected=old, target_only=True))

    def test_target_rows_reconstruct_every_generator_size(self):
        # Check the Python copy bounds against the C renderer after
        # skipping pictures, crossing bars and turning motion off.
        board = self.board
        monitor = board.monitor
        sizes = {}
        for signal in signals.SOURCES[0].values():
            mode = signal.mode
            sizes.setdefault((mode.image_width, mode.height), signal)
        for dimensions, source in sizes.items():
            with self.subTest(dimensions=dimensions):
                board.cables.connect(board.video, cables.packet(0, source.word))
                self.assertEqual(self.step()["active"], 1)
                lock = monitor.status()[:2]
                frame = bytearray(monitor.read(0, source.word))
                offset, size = source.mode.target_band
                self.assertTrue(0 < size < len(frame) // 4)
                for moving, delay in ((True, 100), (True, 940), (False, 100)):
                    monitor.motion(0, moving)
                    self.step(delay)
                    status = monitor.status()
                    self.assertEqual(status[:2], lock)
                    self.assertEqual(bool(status[3]), moving)
                    update = monitor.read(0, source.word, expected=status, target_only=True)
                    self.assertEqual(len(update), size)
                    frame[offset:offset + size] = update
                    self.assertTrue(frame == monitor.read(0, source.word))

    def test_receiver_observations_without_output_route(self):
        board = self.board
        self.step()
        os.pwrite(board.video, bytes(cables.ROUTING.size), cables.FRC)
        wire = board.observe()["sockets"]["cables"]
        self.assertTrue(wire["receiver"]["avi"]["valid"])
        self.assertTrue(wire["receiver"]["cadence"]["observed"])
        self.assertFalse({"active", "avi", "cadence"} & wire.keys())
        self.assertIn("Sampled · no panel route", board_monitor.describe("capture", {"sockets": {"cables": wire}}, ()))
        # Selecting the other path without a lock must not hide this receiver.
        wire["route"] = "converter"
        self.assertIn("HDMI 1 · Receiver", board_monitor.describe("capture", {"sockets": {"cables": wire}}, ()))
        wire["converter"] = dict(port=5, sampled=False)
        lines = board_monitor.describe("capture", {"sockets": {"cables": wire}}, ())
        self.assertEqual(lines[0], "HDMI 5 · Converter")
        self.assertIn("Clock locked · awaiting read", lines)
        self.assertIn("HDMI 1 · Receiver", lines)
        self.assertNotIn("Routed to panel", lines)
        board.cables.connect(board.video, cables.packet(0, 1))
        self.assertNotIn("receiver", board.observe()["sockets"]["cables"])

    def test_sensor(self):
        for count in (0, 255, 256, 4095, None):
            with self.subTest(level=count):
                light.set_light(self.board.video, count)
                self.step(20)
                data = self.board.observe()
                self.assertEqual(data["test"]["sample"], count)
                if count is not None:
                    self.assertEqual(data["sockets"]["light"]["rejected"], 0)
                    self.assertEqual(data["sockets"]["light"]["measured"], count)
        with self.assertRaises(ValueError):
            light.set_light(self.board.video, 4096)

    def test_slider_does_not_overwrite_the_last_read(self):
        board = self.board
        with media.trial_disk("sx7video", 1 << 20) as video:
            light.set_light(video, 0)
            self.assertIsNone(light.light_status(video)["measured"])
        light.set_light(board.video, 0)
        raw = light.light_status(board.video)
        self.assertEqual((raw["level"], raw["measured"]), (0, 1200))
        self.step(20)
        self.assertEqual(light.light_status(board.video)["measured"], 0)

    def test_reconnected_sensor_waits_for_a_fresh_measurement(self):
        board = self.board
        self.step(1040)
        self.assertGreater(light.light_status(board.video)["samples"], 1)
        for gap in (0, 20):
            light.set_light(board.video, None)
            self.assertIsNone(board.observe()["test"]["sample"])
            self.step(gap)
            light.set_light(board.video, 1200)
            raw = light.light_status(board.video)
            self.assertEqual((raw["measured"], raw["samples"], raw["inits"]), (None, 0, 0))
            self.assertIsNone(board.observe()["test"]["sample"])
            self.step(20)
            raw = light.light_status(board.video)
            self.assertEqual((raw["measured"], raw["samples"], raw["inits"]), (1200, 1, 1))
            self.assertEqual(board.observe()["test"]["sample"], 1200)

    def test_keypad(self):
        b = self.board
        b.keypad.command(keys.packet(keys.INPUT | keys.UP))
        self.step(40)
        self.assertEqual(b.observe()["test"]["adc"], (250, 350))
        b.keypad.command(keys.packet(0))
        self.step(240)
        self.assertEqual(b.observe()["test"]["adc"], (1023, 1023))
        self.assertEqual(b.port, 0)

    def test_handset(self):
        b = self.board
        self.assertFalse(b.remote.submit("unknown"))
        self.assertFalse(b.remote.submit("arbitrary data"))
        self.assertTrue(b.remote.submit("mute"))
        self.assertTrue(b.remote.submit("volumeup"))
        self.step()
        amp = b.observe()["sockets"]["amplifier"]
        self.assertEqual((amp["master"], amp["soft_mute"]), (46, 3))
        self.assertEqual(ir.state(b.link)[0], ir.state(b.link)[1])
        self.assertEqual(handset.source(b.observe())[0], "hdmi1")
        self.assertTrue(b.remote.submit("power"))
        self.step()
        self.assertTrue(b.standby)
        self.assertFalse(b.remote.submit("ok"))
        self.assertTrue(b.remote.submit("power"))
        self.step()
        self.assertFalse(b.standby)

    def test_a_held_key(self):
        # The receiving end checks each request too. A long press must pass both.
        b = self.board
        self.assertTrue(b.remote.submit("volumeup", hold=True))
        self.assertFalse(b.remote.submit("volumeup"))
        self.step(7000)
        request, complete = ir.state(b.link)
        self.assertEqual((request, request >> 31, request & 255), (complete, 1, ir.KEYS["volumeup"][0]))
        self.assertTrue(b.remote.submit("volumeup"))

    def test_full_bench_volume_range(self):
        b = self.board
        self.step()
        for button, expected in (("volumedown", [*range(50, 207, 2), 255, 255]),
                                 ("volumeup", [*range(206, -1, -2), 0])):
            for master in expected:
                b.action(button)
                self.step(40)
                data = b.observe()
                controls = data["sockets"]["amplifier"]
                self.assertEqual(controls["master"], master)
                self.assertEqual(controls["blocked"], 3 if master == 255 else 0)
                self.assertEqual(data["audio"]["level"], max(0, round((208 - master) * 100 / 208)))
                self.assertFalse(data["audio"]["muted"])

    def test_amplifier_driver_waits_for_trim_and_reads_back_changes(self):
        b = self.board
        early = b.observe()["sockets"]["amplifier"]
        self.assertTrue(early["shutdown"])
        self.assertEqual((early["trim"], early["transfers"].trims, early["transfers"].volume),
                         ("busy", 1, 0))
        self.step()
        data = b.observe()
        amp = data["sockets"]["amplifier"]
        self.assertEqual((amp["trim"], amp["serial"], amp["fine"], amp["slew"]), ("complete", 5, 0, 1))
        counts = amp["transfers"]
        self.assertEqual((counts.writes, counts.volume, counts.mute), (2, 1, 1))
        self.assertEqual(counts.stops, counts.reads + counts.writes)
        self.step()
        self.assertEqual(b.observe()["sockets"]["amplifier"]["transfers"], counts)
        b.action("volumeup")
        b.action("mute")
        self.step()
        data = b.observe()
        updated = data["sockets"]["amplifier"]["transfers"]
        self.assertEqual((updated.reads, updated.writes, updated.stops),
                         (counts.reads + 1, counts.writes + 1, counts.stops + 2))
        lines = board_monitor.describe("amp", data, ())
        for text in ("Master      0x2e · 1 dB", "Soft mute   Both", "Slew        1,024 steps",
                     "Serial      I²S", "Word size   24 bits", "Gain writes   2", "Rejected      0"):
            self.assertIn(text, lines)

    def test_amplifier_legacy_and_reserved_settings(self):
        b = self.board
        self.step()
        os.pwrite(b.video, bytes((0xcf, 0xff, 0x30, 0x81, 0, 0, 0, 0)), 0x6520)
        data = b.observe()
        lines = board_monitor.describe("amp", data, ())
        self.assertIn("No configuration report", lines)
        self.assertIn("Master      0xcf · Reserved", lines)
        self.assertIn("Channel 1   0xff · Mute", lines)
        self.assertIn("Soft mute   Channel 1", lines)
        os.pwrite(b.video, bytes((9, 3, 4, 0x80)), 0x6524)
        lines = board_monitor.describe("amp", b.observe(), ())
        for text in ("Slew        Reserved", "Serial      Reserved", "Word size   —", "Fine gain   0.375 dB"):
            self.assertIn(text, lines)

    def test_passive_plugs_do_not_change_hdmi_route_or_audio(self):
        board = self.board
        changes = events.Changes()
        self.step()
        changes.sample(board, board.observe())
        for port, plug in ((5, 1), (5, 2), (6, 1), (7, 1), (8, 1)):
            socket = cables.SOCKETS[port]
            name = socket.devices[plug - 1]
            board.cables.connect(board.video, cables.packet(port, plug))
            self.step(20)
            data = board.observe()
            self.assertEqual(data["sockets"]["cables"]["active"], 1)
            self.assertIsNone(data["tone"])
            self.assertIn("  " + name, board_monitor.describe("limits", data, ()))
            self.assertIn(f"{socket.name} · {name} · cable state only", changes.sample(board, data))
            self.assertEqual(changes.sample(board, data), [])
        board.cables.connect(board.video, cables.packet(8, 0))
        self.assertIn("Optical out · Disconnected · cable state only", changes.sample(board, board.observe()))

    def test_standby_keeps_the_screen_off_after_converter_reset(self):
        b = self.board
        changes = events.Changes()

        def observe():
            return changes.sample(b, b.observe())

        self.assertIn("Amplifier shutdown", observe())
        self.step()
        self.assertIn("Amplifier unmuted", observe())
        b.action("mute")
        self.step()
        self.assertIn("Both channels muted", observe())
        self.assertEqual(observe(), [])
        b.action("screenoff")
        self.assertIn("Screen off", observe())
        b.action("power")
        b.screen_off = False  # The CPU machine resets the converter here.
        self.assertEqual(observe(), ["Standby"])
        self.assertEqual(observe(), [])
        b.action("power")
        wake = observe()
        self.assertIn("Main power on", wake)
        self.assertIn("Screen on", wake)


class Clock(unittest.TestCase):
    def test_bad_divisor_before_media_access(self):
        for divisor in (0, True, 1.0, 3, "4", -2):
            with self.subTest(divisor=divisor), self.assertRaisesRegex(ValueError, "clock"):
                machine.Machine(None, None, clock_divisor=divisor)

    def test_clock_option_reaches_every_processor_and_wake(self):
        # Inspect the actual sandbox commands without spawning an engine.
        guest = machine.Machine.__new__(machine.Machine)
        guest.programs = {name: b"fixture" for name in engines.ENGINE_NAMES}
        guest.link, guest.bus, guest.tasks = 9, 10, {}
        guest.cpu = guest.controller_group = None
        with patch.object(machine.process, "launch_isolated") as launch, patch.object(os, "set_blocking"):
            for divisor in machine.CLOCK_DIVISORS:
                guest.clock_divisor = divisor
                for name in ("arm", "mcu", "display", "av", "arm"):
                    program = {"arm": "qemu-system-arm", "mcu": "lumo-controller"}.get(name, "qemu-system-mipsel")
                    guest.launch(name, program, [], [], b"rom" if name == "mcu" else None)
                    args = launch.call_args.args[1]
                    env = {args[i + 1]: args[i + 2] for i in range(args.index("--")) if args[i] == "--setenv"}
                    self.assertEqual(env.get("LUMO_SX7A_DIVISOR"), None if divisor == 1 else str(divisor))
                    self.assertEqual("LUMO_MCU_FD" in env, name == "mcu")

    def test_transmitter_clock(self):
        guest = machine.Machine.__new__(machine.Machine)
        guest.clock_divisor = 4
        guest.started = 200
        with patch("sim.board.time.monotonic_ns", return_value=1200), \
                patch.object(guest, "advance") as advance, patch.object(guest, "observe"):
            guest.poll()
            advance.assert_called_once_with(250)


class Storage(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.")))

    def geometry(self, size):
        return replace(profile.DEFAULT, regions=(("user", size),))

    def test_reject_media(self):
        source = self.folder / "source"
        source.write_bytes(b"short")
        link = self.folder / "link"
        link.symlink_to(source)
        for path in (source, link, self.folder, "/dev/null"):
            with self.subTest(path=path), self.assertRaises(ValueError), ExitStack() as stack:
                machine.copy_card(stack, path)

    def test_disposable_copy(self):
        source = self.folder / "card"
        source.write_bytes(b"demo")
        with ExitStack() as stack:
            fd = machine.copy_card(stack, source, model=self.geometry(4))
            self.assertEqual(os.pread(fd, 4, 0), b"demo")
            os.pwrite(fd, b"test", 0)
            self.assertEqual(os.fstat(fd).st_nlink, 0)
        self.assertEqual(source.read_bytes(), b"demo")

    def standby_card(self):
        card = machine.Machine.__new__(machine.Machine)
        card.standby = True
        card.tasks = {"mcu": object()}
        card.link = self.enterContext(media.trial_disk("sx7mcu", profile.MIB))
        card.power = controller.power_events(card.link)
        card.model = self.geometry(15)
        source = self.folder / "source.img"
        source.write_bytes(b"boot" + bytes(11))
        card.card = machine.copy_card(self.enterContext(ExitStack()), source, model=card.model)
        os.pwrite(card.card, b"edit", 4)
        return card, source

    def test_export_standby_card(self):
        board, source = self.standby_card()
        with patch.object(machine, "COPY_CHUNK", 4), patch.object(machine.fcntl, "ioctl", side_effect=OSError):
            for name in ("saved.img", "saved.img.gz"):
                target = self.folder / name
                steps = []
                board.save_card(target, progress=lambda done, total: steps.append((done, total)))
                self.assertEqual(steps, [(n, 15) for n in (0, 4, 8, 12, 15)])
                self.assertEqual(target.stat().st_mode & 0o777, 0o600)
                with ExitStack() as stack:
                    copy = machine.copy_card(stack, target, model=board.model)
                    self.assertEqual(os.read(copy, 16), b"bootedit" + bytes(7))
                self.assertEqual(os.lseek(board.card, 0, os.SEEK_CUR), 0)
        self.assertEqual(source.read_bytes(), b"boot" + bytes(11))

    def test_export_never_overwrites(self):
        board, source = self.standby_card()
        link = self.folder / "symlink.img"
        link.symlink_to(source)
        for target in (source, link):
            with self.assertRaises(FileExistsError):
                board.save_card(target)
        dest = self.folder / "race.img"

        def race(done, total):
            if done == total:
                dest.write_bytes(b"other")

        with self.assertRaises(FileExistsError):
            board.save_card(dest, progress=race)
        self.assertEqual(dest.read_bytes(), b"other")
        self.assertEqual(source.read_bytes(), b"boot" + bytes(11))
        self.assertEqual(set(self.folder.iterdir()), {source, link, dest})

    def test_export_requires_continuous_standby(self):
        board, source = self.standby_card()
        dest = self.folder / "out.img.gz"
        board.tasks["arm"] = object()
        with self.assertRaisesRegex(ValueError, "standby"):
            board.save_card(dest)
        del board.tasks["arm"]
        with self.assertRaises(ValueError):
            board.save_card(self.folder / "card.zip")

        def cancel(done, total):
            if done == total:
                raise InterruptedError

        def wake(done, total):
            if done == total:
                os.pwrite(board.link, controller.POWER.pack(1, 1), controller.POWER_EVENTS)

        with self.assertRaises(InterruptedError):
            board.save_card(dest, progress=cancel)
        with self.assertRaisesRegex(ValueError, "standby"):
            board.save_card(dest, progress=wake)
        self.assertEqual(set(self.folder.iterdir()), {source})

    def test_streamed_cards_keep_trailing_holes_and_originals(self):
        image = b"demo" + bytes(9)
        for name, data in (("test card", image), ("test card.gz", gzip.compress(image))):
            source = self.folder / name
            source.write_bytes(data)
            steps = []
            with (self.subTest(name=name), ExitStack() as stack, patch.object(machine, "CARD_BYTES", len(image)),
                  patch.object(machine, "COPY_CHUNK", 4), patch.object(machine.fcntl, "ioctl", side_effect=OSError)):
                fd = machine.copy_card(stack, source, model=self.geometry(len(image)),
                                       progress=lambda done, total: steps.append((done, total)))
                self.assertEqual(os.read(fd, 14), image)
                self.assertEqual(os.fstat(fd).st_nlink, 0)
                self.assertEqual(steps, [(n, 13) for n in (0, 4, 8, 12, 13)])
                os.pwrite(fd, b"edit", 0)
            self.assertEqual(source.read_bytes(), data)

    def test_gzip_must_match_card_size_and_checksum(self):
        source = self.folder / "card.gz"
        data = gzip.compress(b"demo")
        oversized = gzip.compress(bytes(1024 * 1024))
        cases = [b"invalid", data[:-1], gzip.compress(b"ab"), gzip.compress(b"excess"),
                 data[:-8] + bytes(4) + data[-4:], oversized[:-4] + data[-4:],
                 data + data, data[:-10] + data[-4:]]
        for item in cases:
            source.write_bytes(item)
            with (self.subTest(size=len(item)), self.assertRaises(ValueError), ExitStack() as stack):
                machine.copy_card(stack, source, model=self.geometry(4))

    def test_cancel_or_source_change_prevents_boot(self):
        source = self.folder / "card.gz"
        archive = gzip.compress(b"example")
        source.write_bytes(archive)

        def stop(done, total):
            if 0 < done < total:
                raise InterruptedError("cancelled")

        def change(done, total):
            if done == total:
                source.write_bytes(archive + b"!")

        with patch.object(machine, "COPY_CHUNK", 4):
            with self.assertRaises(InterruptedError), ExitStack() as stack:
                machine.copy_card(stack, source, model=self.geometry(7), progress=stop)
            self.assertEqual(source.read_bytes(), archive)
            with self.assertRaisesRegex(OSError, "changed"), ExitStack() as stack:
                machine.copy_card(stack, source, model=self.geometry(7), progress=change)

    def test_controller_release(self):
        with media.trial_disk("sx7mcu", 1024 * 1024) as link:
            self.assertIsNone(machine.uploaded(link))
            os.pwrite(link, b"\1", 0)
            with self.assertRaises(ValueError):
                machine.uploaded(link)
            os.pwrite(link, b"\2", 4)
            os.pwrite(link, b"\x80\xfe", controller.HEADER.size)
            self.assertEqual(machine.uploaded(link), b"\x80\xfe")

    def test_controller_counters_stop_before_mailbox_data(self):
        counts = (1, 3840, 0xffffffff, 17, 12, 5, 2, 44000)
        with media.trial_disk("sx7mcu", controller.HEADER.size) as link:
            raw = controller.HEADER.pack(*counts, 3, b"request contents", b"reply contents")
            os.pwrite(link, raw, 0)
            with patch("sim.sx7_controller.os.pread", wraps=os.pread) as read:
                report = controller.activity(link)
                read.assert_called_once_with(link, 32, 0)
            self.assertEqual(report, counts)
        data = dict(controller=report, power=(2, 1), watchdog_requests=7,
                    sockets=dict(controller_ticks=controller.CLOCK_HZ * 5 // 4))
        lines = board_monitor.describe("controller", data, ())
        for text in ("Clock         1.25 s", "Stops         2", "Restarts      1", "Uploaded      3,840 B",
                     "ADC samples   44,000", "Watchdog req. 7", "ARM requests  17", "ARM acks      12",
                     "C52 replies   5", "C52 IRQs      2", "Instructions  4,294,967,295"):
            self.assertIn(text, lines)
        self.assertNotIn("contents", "\n".join(lines))
        with media.trial_disk("sx7mcu", 31) as short:
            with self.assertRaisesRegex(ValueError, "Incomplete controller counters"):
                controller.activity(short)
