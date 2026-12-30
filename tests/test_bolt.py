# SPDX-License-Identifier: GPL-2.0-or-later
"""Read the USB receiver's shared report queue independently of its producer."""

import os
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from sim import profile, usb
from sim.bolt import Bolt


BASE = 0xd2000


class BoltTest(unittest.TestCase):
    def setUp(self):
        self.fd = self.enterContext(tempfile.TemporaryFile()).fileno()
        os.ftruncate(self.fd, BASE + 48 + 3 * 256 * 16)
        with patch.object(usb.usb_media, "sample_drive", return_value=None):
            self.ports = usb.Ports(None, profile.DEFAULT)
        self.ports.set_port(0, usb.SAMPLE)
        self.ports.video = self.fd
        self.ports.monitor = SimpleNamespace(channel=True, request=self.request)
        self.bolt = Bolt(SimpleNamespace(video=self.fd, usb=self.ports))
        self.bolt.plug()

    def request(self, command, **args):
        if command == "device_add":
            self.assertEqual(args, dict(id="external1", driver="lumo-bolt", bus="usb-bus.2", port="1"))
            self.configure()
        else:
            self.assertEqual(command, "device_del")
            self.assertEqual(args, dict(id="external1", wait_deleted="external1"))

    def configure(self, *, cursor=0, reset=1, active=1):
        os.pwrite(self.fd, struct.pack("<12I", 0x424f4c54, active, 0, 0, reset, 0, *([cursor] * 6)), BASE)

    def read(self):
        return [report for endpoint in range(3) for report in self.drain(endpoint)]

    def drain(self, endpoint):
        head, _, _, tail = struct.unpack("<4I", os.pread(self.fd, 16, BASE + 24 + 4 * endpoint))
        count = (head - tail) & 0xffffffff
        self.assertLessEqual(count, 256)
        reports = []
        for i in range(count):
            offset = BASE + 48 + endpoint * 4096 + (tail + i) % 256 * 16
            interface, size, data = struct.unpack("<BB14s", os.pread(self.fd, 16, offset))
            self.assertEqual(interface, endpoint)
            self.assertEqual(size, (8, 7, 2)[interface])
            self.assertFalse(any(data[size:]))
            reports.append((interface, data[:size]))
        os.pwrite(self.fd, struct.pack("<I", head), BASE + 36 + 4 * endpoint)
        return reports

    def test_port_selection(self):
        self.assertEqual(self.ports.selected, [usb.SAMPLE, usb.BOLT])
        with self.assertRaises(ValueError):
            self.ports.set_port(0, usb.BOLT)
        self.bolt.unplug()
        self.assertEqual(self.ports.selected, [usb.SAMPLE, usb.EMPTY])

    def test_hold_tap_release_and_consumer(self):
        self.bolt.hold(0xe0)  # left Control
        self.bolt.hold("a")
        self.bolt.press("B")
        self.bolt.release("a")
        self.bolt.release()
        self.bolt.consumer(0xcd)
        keys = [bytes([1, 0]), bytes([1, 0, 4]), bytes([3, 0, 4, 5]), bytes([1, 0, 4]), b"\1", b""]
        self.assertEqual(self.read(), [(0, row.ljust(8, b"\0")) for row in keys] + [(2, b"\xcd\0"), (2, bytes(2))])

    def test_ascii_and_caps_lock(self):
        self.bolt.type_ascii("aAz0!+?~\\ \n")
        reports = self.read()
        expected = [(0, 4), (2, 4), (0, 29), (0, 39), (2, 30), (2, 46), (2, 56), (2, 53), (0, 49), (0, 44), (0, 40)]
        self.assertEqual([(row[0], row[2]) for _, row in reports[::2]], expected)
        self.assertEqual(reports[1::2], [(0, bytes(8))] * len(expected))
        os.pwrite(self.fd, struct.pack("<I", 2), BASE + 12)
        self.assertEqual(self.bolt.status()["leds"], 2)
        self.bolt.type("aA")
        self.assertEqual([r[0] for _, r in self.read()], [2, 0, 0, 0])

    def test_wheel_buttons_and_resolution(self):
        self.bolt.move(-32768, 32767, buttons=24)
        self.bolt.scroll(119)
        self.bolt.scroll(-238)
        self.assertEqual(self.bolt.status()["pending"], 1)
        self.bolt.scroll(-1)
        self.bolt.scroll(8, raw=True)
        self.bolt.move(0, 0, buttons=0)
        os.pwrite(self.fd, struct.pack("<I", 1), BASE + 8)
        self.assertEqual(self.bolt.status()["mouse_multiplier"], 1)
        self.bolt.scroll(1)
        self.bolt.scroll(-120)
        expected = [(24, -32768, 32767, 0), (24, 0, 0, -1), (24, 0, 0, 8),
                    (0, 0, 0, 0), (0, 0, 0, 1), (0, 0, 0, -120)]
        self.assertEqual(self.read(), [(1, struct.pack("<Bhhh", *row)) for row in expected])

    def test_busy_consumer_does_not_block_keyboard(self):
        for _ in range(128):
            self.bolt.consumer(0xcd)
        with self.assertRaises(BufferError):
            self.bolt.consumer(0xcd)
        self.bolt.press("a")
        self.assertEqual(len(self.drain(0)), 2)
        self.assertEqual(self.bolt.status()["pending"], 256)

    def test_full_queue_wrap_and_flush(self):
        self.configure(cursor=0xffffffff)
        self.bolt.type("x" * 127)
        self.bolt.hold("y")
        with self.assertRaises(BufferError):
            self.bolt.press("a")
        self.assertEqual(self.bolt.status()["pending"], 255)
        self.bolt.release()
        self.assertEqual(self.bolt.status()["pending"], 256)
        with self.assertRaises(TimeoutError):
            self.bolt.flush(timeout=0)
        with patch("sim.bolt.time.sleep", side_effect=lambda _: self.read()):
            self.bolt.flush()
        self.assertEqual(self.bolt.status()["pending"], 0)
        self.bolt.flush(timeout=0)
        self.bolt.type_ascii("".join(map(chr, range(128))))
        self.assertEqual(len(self.read()), 256)

    def test_unplug_while_held_and_reset(self):
        self.bolt.hold("A")
        self.bolt.move(5, 3, buttons=31)
        self.bolt.scroll(119)
        self.assertEqual(len(self.read()), 2)
        self.bolt.unplug()
        self.assertFalse(self.bolt.status()["attached"])
        self.assertFalse(self.read())  # unplug does not enqueue a synthetic release
        with self.assertRaises(RuntimeError):
            self.bolt.release()
        self.bolt.plug()
        self.bolt.scroll(1)
        self.bolt.move(0, 0)
        self.bolt.hold(4)
        self.assertEqual(self.read(), [(0, b"\0\0\4" + bytes(5)), (1, bytes(7))])
        self.configure(reset=2)
        self.bolt.hold(4)
        self.assertEqual(self.bolt.status()["reset_count"], 2)
        self.assertEqual(self.read(), [(0, b"\0\0\4" + bytes(5))])
        self.configure(active=0, reset=3)
        self.assertFalse(self.bolt.status()["configured"])
        self.assertEqual(self.bolt.status()["reset_count"], 3)
        with self.assertRaises(RuntimeError):
            self.bolt.type("a")
        self.bolt.unplug()
        self.ports.selected[1] = usb.SAMPLE
        self.bolt.unplug()
        with self.assertRaises(ValueError):
            self.bolt.plug()
        self.assertEqual(self.ports.selected, [usb.SAMPLE, usb.SAMPLE])

    def test_invalid_input_has_no_partial_side_effect(self):
        for action in (lambda: self.bolt.type("validé"), lambda: self.bolt.hold(True),
                       lambda: self.bolt.hold(102), lambda: self.bolt.press("x", modifiers=256),
                       lambda: self.bolt.move(0, -32769), lambda: self.bolt.move(0, 0, buttons=32),
                       lambda: self.bolt.consumer(1024), lambda: self.bolt.scroll(32768)):
            with self.assertRaises(ValueError):
                action()
        self.assertFalse(self.read())
        for key in "abcdef":
            self.bolt.hold(key)
        with self.assertRaises(ValueError):
            self.bolt.hold("g")
        self.assertEqual(len(self.read()), 6)
