# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional guest uplinks and Bluetooth, without starting a router or using a real radio."""

from contextlib import ExitStack
import os
import struct
import unittest
from unittest.mock import MagicMock, patch

from sim import board_monitor, engines, machine, media, network, profile


class Choices(unittest.TestCase):
    def test_offline_by_default_and_unknown_rejected(self):
        self.assertEqual(network.enabled("offline"), ())
        self.assertEqual(network.enabled("wifi"), ("wifi",))
        self.assertEqual(network.enabled("both"), ("ethernet", "wifi"))
        for mode in ("", "lan", None, "Offline"):
            with self.subTest(mode=mode), self.assertRaisesRegex(ValueError, "network"):
                network.enabled(mode)

    def test_machine_rejects_unknown_network_before_any_media_access(self):
        with self.assertRaisesRegex(ValueError, "network"):
            machine.Machine(None, None, network_mode="tap")


class Radio(unittest.TestCase):
    def test_radio_cannot_share_an_uplink(self):
        for mode in ("ethernet", "wifi", "both"):
            with self.subTest(mode=mode), self.assertRaisesRegex(ValueError, "offline"):
                machine.Machine(None, None, radio=object(), network_mode=mode)

    def test_radio_lifetime_includes_arm_on_each_boot(self):
        events = []

        class Radio:
            def start(self, fd):
                events.append(("start", fd))

            def stop(self):
                events.append("stop")

        class Guest(machine.Machine):
            def launch(self, name, binary, arguments, descriptors, rom=None):
                events.append(name)
                self.cpu.callback(events.append, "halt")

        with (patch.object(machine, "engines", return_value={}),
              patch.object(machine.decoder, "build", return_value=None),
              patch.object(machine, "copy_card", return_value=0),
              patch.object(machine.usb, "Ports") as ports, ExitStack() as stack):
            ports.return_value.opening.return_value.__enter__.return_value = ([], [])
            guest = Guest(stack, None, radio=Radio())
            guest.cpu.close()
            guest.start_arm()
        self.assertEqual(events, [("start", guest.wifi), "arm", "halt", "stop"] * 2)


class Status(unittest.TestCase):
    def setUp(self):
        self.fd = self.enterContext(media.trial_disk("sx7wifi", profile.MIB))

    def counters(self, **values):
        names = ("active", "tx", "rx", "missed", "invalid", "phy", "irq", "resets",
                 "packets", "filtered", "replies", "dhcp", "dns", "outbound", "inbound", "tcp")
        os.pwrite(self.fd, network.STATS.pack(*(values.get(name, 0) for name in names)), 0)

    def test_usb_reset_after_enumeration_even_while_offline(self):
        self.counters(resets=2)
        with network.unchanged_usb(self.fd) as before:
            self.assertEqual(before, 2)
            self.counters(resets=2, tx=8, irq=11)
        with self.assertRaisesRegex(RuntimeError, "reset count changed from 2 to 3"):
            with network.unchanged_usb(self.fd):
                self.counters(resets=3)
        self.assertEqual(network.usb_resets(self.fd), 3)

    def test_state_follows_the_most_advanced_reply(self):
        self.counters()
        self.assertEqual(network.link_status(self.fd, "ethernet")["state"], "Starting")
        steps = [(dict(active=1), "Ready"), (dict(dhcp=1), "DHCP reply"), (dict(dns=2), "DNS reply"),
                 (dict(outbound=3), "Connecting"), (dict(inbound=4), "Internet reply"), (dict(tcp=1), "TCP reply")]
        values = {}
        for change, state in steps:
            values.update(change)
            self.counters(**values)
            self.assertEqual(network.link_status(self.fd, "ethernet")["state"], state)

    def test_wifi_reports_association_before_traffic(self):
        self.counters(active=1, dhcp=1)
        self.assertEqual(network.link_status(self.fd, "wifi")["state"], "Not joined")
        os.pwrite(self.fd, network.RADIO.pack(2, 0, 0), network.RADIO_OFFSET)
        self.assertEqual(network.link_status(self.fd, "wifi")["state"], "Scanning")
        os.pwrite(self.fd, network.RADIO.pack(2, 1, 0), network.RADIO_OFFSET)
        status = network.link_status(self.fd, "wifi")
        self.assertEqual(status["state"], "DHCP reply")
        self.assertTrue(status["joined"])

    def test_layout_matches_lumo_net(self):
        # SX7Net: 16 counters, then two rings of head, tail and 128 packets of 1520 bytes.
        self.assertEqual(network.STATS.size, 64)
        self.assertEqual(network.RADIO_OFFSET, 64 + 2 * (8 + 128 * 1520))
        self.assertEqual(network.ROUTER_COUNTERS, slice(32, 64))


class Routers(unittest.TestCase):
    def setUp(self):
        self.stack = self.enterContext(ExitStack())
        self.adapters = {"ethernet": self.stack.enter_context(media.trial_disk("sx7lan", profile.MIB)),
                         "wifi": self.stack.enter_context(media.trial_disk("sx7wifi", profile.MIB))}
        self.programs = {name: name.encode() for name in engines.ENGINE_NAMES}
        self.launch = self.enterContext(patch.object(network.process, "launch_isolated"))
        self.proc = MagicMock()
        self.proc.poll.return_value = None
        self.launch.return_value = self.proc

    def uplinks(self, mode):
        return network.Uplinks(self.stack, self.programs, self.adapters, mode)

    def active(self, kind):
        return struct.unpack("<I", os.pread(self.adapters[kind], 4, 0))[0]

    def test_offline_starts_nothing(self):
        links = self.uplinks("offline")
        links.start()
        self.launch.assert_not_called()
        self.assertEqual(links.status(), {})

    def test_each_enabled_adapter_gets_its_own_networked_router(self):
        links = self.uplinks("both")
        os.pwrite(self.adapters["wifi"], struct.pack("<8I", *range(1, 9)), 32)
        links.start()
        self.assertEqual(self.launch.call_count, 2)
        for (_, cmd, fds), kind in zip((c.args for c in self.launch.call_args_list), ("ethernet", "wifi")):
            fd = self.adapters[kind]
            at = cmd.index("--")
            self.assertEqual(cmd[at - 4:at], ["--share-net", "--ro-bind", "/etc/resolv.conf", "/etc/resolv.conf"])
            self.assertEqual(cmd[at + 1:], ["/inputs/simulator", str(fd), kind])
            self.assertIn("--unshare-all", cmd)
            self.assertIn(fd, fds)
        # The router's counters start from zero for each boot.
        self.assertEqual(os.pread(self.adapters["wifi"], 32, 32), bytes(32))

    def test_stop_drops_the_link_and_status_reports_a_dead_router(self):
        links = self.uplinks("ethernet")
        links.start()
        os.pwrite(self.adapters["ethernet"], struct.pack("<I", 1), 0)
        self.assertEqual(links.status()["ethernet"]["state"], "Ready")
        self.proc.poll.return_value = 1
        self.assertEqual(links.status(), {"ethernet": {"state": "Stopped"}})
        self.assertEqual(self.active("ethernet"), 0)
        os.pwrite(self.adapters["ethernet"], struct.pack("<I", 1), 0)
        links.stop()
        self.assertEqual(self.active("ethernet"), 0)
        self.assertEqual(links.status(), {})

    def test_restart_replaces_routers(self):
        links = self.uplinks("wifi")
        links.start()
        links.start()
        self.assertEqual(self.launch.call_count, 2)
        self.assertEqual(list(links.routers), ["wifi"])


class Monitor(unittest.TestCase):
    def test_network_topic(self):
        describe = lambda net: board_monitor.describe("network", {"network": net}, ())
        self.assertEqual(describe(dict(mode="offline", links={})), ["Offline · no host networking"])
        self.assertEqual(describe(dict(mode="wifi", links={})), ["Standby · uplink stopped"])
        lines = describe(dict(mode="ethernet", links={"ethernet": dict(
            state="DNS reply", sent=5, received=4, dhcp=2, dns=1, outbound=0, inbound=0, filtered=3)}))
        self.assertEqual(lines[0], "Ethernet    DNS reply")
        self.assertIn("  Filtered  3", lines)
