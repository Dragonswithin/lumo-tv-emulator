# SPDX-License-Identifier: GPL-2.0-or-later
"""Private processor channel and storage samples. No QEMU process required."""
import json
import socket
import unittest
from unittest.mock import patch

from sim import board_monitor, qmp


class MonitorTest(unittest.TestCase):
    def setUp(self):
        self.monitor = qmp.Monitor()
        host, engine = socket.socketpair()
        self.monitor.channel = self.enterContext(host)
        self.engine = self.enterContext(engine)
        host.settimeout(.2)
        engine.settimeout(.2)
        self.time = self.enterContext(patch("sim.qmp.time.monotonic", return_value=1.0))

    def expect(self, name, sequence):
        request = json.loads(self.engine.recv(4096))
        self.assertEqual(request["execute"], name)
        self.assertEqual(request["id"], sequence)

    def test_short_sample_and_busy_clock(self):
        m = self.monitor
        self.assertIsNone(m.poll_blocks())
        self.expect("query-blockstats", 1)
        self.engine.sendall(b'{"event":"STOP"}\n{"id":1,"ret')
        self.time.return_value = 4.0
        for _ in range(3):
            self.assertIsNone(m.poll_blocks())
        self.assertEqual(m.sequence, 1)  # no second request even after the deadline
        self.engine.sendall(b'urn":[{}]}\r\n')
        self.assertEqual(m.poll_blocks(), [{}])
        self.assertIsNone(m.poll_blocks())
        self.expect("query-blockstats", 2)
        self.engine.sendall(b'{"id":2,"return":[]}\n')
        self.assertEqual(m.poll_blocks(), [])
        self.assertIsNone(m.poll_blocks())
        self.assertEqual(m.sequence, 2)

    def test_hotplug_discards_older_sample_and_waits_for_deletion(self):
        m = self.monitor
        self.assertIsNone(m.poll_blocks())
        self.expect("query-blockstats", 1)
        self.engine.sendall(b'{"id":1,"return":[{}]}\n{"id":2,"return":{}}\n'
                            b'{"event":"DEVICE_DELETED","data":{"device":"external0"}}\n')
        self.assertEqual(m.request("device_del", id="external0", wait_deleted="external0"), {})
        self.expect("device_del", 2)
        self.assertIsNone(m.poll_blocks())
        self.expect("query-blockstats", 3)
        self.engine.sendall(b'{"id":3,"return":[]}\n')
        self.assertEqual(m.poll_blocks(), [])

    def test_standby_drops_partial_reply(self):
        m = self.monitor
        self.assertIsNone(m.poll_blocks())
        self.engine.sendall(b'{"id":1')
        self.assertIsNone(m.poll_blocks())
        m._disconnect()
        self.assertFalse(m.buffer)
        self.assertIsNone(m.pending)
        self.assertIsNone(m.poll_blocks())

    def test_closed_socket_and_bound(self):
        self.engine.sendall(b" " * 65536)
        with self.assertRaisesRegex(RuntimeError, "Oversized"):
            self.monitor._receive()
        self.monitor.buffer.clear()
        self.engine.close()
        with self.assertRaisesRegex(RuntimeError, "Incomplete"):
            self.monitor._receive()


class StorageTest(unittest.TestCase):
    def test_distinguish_usb_failures_and_completed_card_io(self):
        rows = [{"node-name": "sample0", "stats": {"rd_operations": 7}}]
        self.assertIsNone(qmp.CardIO.sample(rows))
        rows.append({"device": "emmc", "stats": {
            "rd_operations": 10, "wr_operations": 1, "rd_bytes": 5120, "wr_bytes": 4096,
            "failed_rd_operations": 0, "failed_wr_operations": 2}})
        card = qmp.CardIO.sample(rows)
        self.assertEqual(card, qmp.CardIO(10, 1, 5120, 4096, 0, 2))
        lines = board_monitor.describe("storage", {"card_io": card, "usb_reads": (7, 0)}, ("sample", "empty"))
        self.assertIn("Bytes written  4,096", lines)
        self.assertIn("Write errors   2", lines)
        self.assertIn("USB 1  sample · 7 reads", lines)
        self.assertIn("USB 2  Disconnected", lines)
        self.assertNotIn("Host read time", "\n".join(lines))
        rows[-1]["stats"].update(rd_total_time_ns=5_325_000_000, wr_total_time_ns=6_500_000)
        data = dict(card_io=qmp.CardIO.sample(rows), usb_reads=())
        lines = board_monitor.describe("storage", data, ())
        self.assertIn("Host read time 5.325 s", lines)
        self.assertIn("Host write time 0.006 s", lines)

    def test_no_sample_and_older_engine_without_accounting(self):
        for card, state in ((None, "Waiting for card counters"),
                            (qmp.CardIO(0, 0, 0, 0, 0, 0), "No transfers reported")):
            data = {"card_io": card, "usb_reads": ()}
            self.assertIn(state, board_monitor.describe("storage", data, ()))
