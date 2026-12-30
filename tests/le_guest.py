# SPDX-License-Identifier: GPL-2.0-or-later
"""Bumble host -> test ARM -> EHCI1 -> emulated combo module -> LocalLink.

The Python host supplies the Bluetooth stack for this synthetic ARM test
only. A Lumo guest supplies its own stack on the same USB endpoints.
"""
import asyncio
from collections import deque
from contextlib import ExitStack
import os
from pathlib import Path
import struct
import tempfile

from bumble import device, gatt, hci, keys, pairing

from sim import demo, machine, network
from sim.le_accessories import DEFAULT, FIXTURES, NAMES
from sim.le_radio import Radio


class Arm:
    """Exchange complete H4 packets through the test ARM's USB mailboxes."""

    BASE = 0x13000

    def __init__(self, board):
        self.ram = board.ram
        self.pending = deque()
        self.event = bytearray()
        self.acl = bytearray()
        self.commands = self.data = 0

    def set_packet_sink(self, sink):
        self.sink = sink

    def on_packet(self, packet):
        assert (packet[0] == 1 and 4 <= len(packet) <= 259 or
                packet[0] == 2 and 5 <= len(packet) <= 513)
        self.pending.append(packet)

    def receive(self, kind, position, buffer, size, payload):
        if not size:
            return
        assert size <= (16 if kind == 4 else 512)
        buffer.extend(os.pread(self.ram, size, self.BASE + payload))
        os.pwrite(self.ram, bytes(4), self.BASE + position)
        if kind == 4:
            assert len(buffer) >= 2
            total = buffer[1] + 2
        else:
            assert len(buffer) >= 4
            total = int.from_bytes(buffer[2:4], "little") + 4
        assert len(buffer) <= total
        if len(buffer) == total:
            packet = bytes([kind]) + bytes(buffer)
            buffer.clear()
            self.sink.on_packet(packet)

    async def pump(self):
        while True:
            busy, event, acl, error = struct.unpack("<4I", os.pread(self.ram, 16, self.BASE))
            assert not error, f"ARM USB error {error:#x}"
            if self.pending and not busy:
                packet = self.pending.popleft()
                self.commands += packet[0] == 1
                self.data += packet[0] == 2
                os.pwrite(self.ram, packet[1:], self.BASE + 0x100)
                os.pwrite(self.ram, struct.pack("<HH", len(packet) - 1, packet[0]), self.BASE)
            self.receive(4, 4, self.event, event, 0x300)
            self.receive(2, 8, self.acl, acl, 0x400)
            await asyncio.sleep(.001)


async def scan(tv, radio):
    found = set()
    ready = asyncio.Event()
    expected = {radio.status(name)["address"] for name in NAMES}

    def seen(ad):
        found.add(str(ad.address))
        if found == expected:
            ready.set()

    tv.on("advertisement", seen)
    await tv.start_scanning(legacy=True, active=False)
    try:
        await asyncio.wait_for(ready.wait(), 4)
    finally:
        await tv.stop_scanning()
        tv.remove_listener("advertisement", seen)
    print("PASS  All six virtual advertisements crossed USB")


async def attach(tv, radio, name, *, reconnect=False):
    secure = name != "mouse"  # exercise both pairing modes on the same controller
    tv.pairing_config_factory = lambda _: pairing.PairingConfig(
        sc=secure, mitm=False, identity_address_type=pairing.PairingConfig.AddressType.RANDOM)
    connection = await tv.connect(hci.Address(radio.status(name)["address"]))
    if reconnect:
        await connection.encrypt()
    else:
        await connection.pair()
        assert connection.sc == secure
    assert connection.is_encrypted
    peer = device.Peer(connection)
    await peer.discover_all()
    service, = peer.get_services_by_uuid(gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE)
    mapping, = service.get_characteristics_by_uuid(gatt.GATT_REPORT_MAP_CHARACTERISTIC)
    report, = service.get_characteristics_by_uuid(gatt.GATT_REPORT_CHARACTERISTIC)
    ref, = [d for d in report.descriptors if d.type == gatt.GATT_REPORT_REFERENCE_DESCRIPTOR]
    assert await mapping.read_value() == FIXTURES[name].report_map
    if name == "broken":
        # An incomplete Report ID must be visible to a parser. A receiver
        # must leave this report unsubscribed even though its length looks OK.
        assert FIXTURES[name].report_map.endswith(b"\x85")
        assert not radio.status(name)["subscribed"]
        await connection.disconnect()
        print("PASS  Truncated HID map reached the host")
        return
    assert await ref.read_value() == b"\x01\x01"
    assert await report.read_value() == FIXTURES[name].neutral
    battery, = peer.get_services_by_uuid(gatt.GATT_BATTERY_SERVICE)
    level, = battery.get_characteristics_by_uuid(gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC)
    assert await level.read_value() == bytes([radio.status(name)["battery"]])
    if not reconnect:
        levels = asyncio.Queue()
        await peer.subscribe(level, levels.put_nowait)
        radio.set_battery(name, 17)
        assert await asyncio.wait_for(levels.get(), 2) == bytes([17])
    reports = asyncio.Queue()
    await peer.subscribe(report, reports.put_nowait)
    assert radio.status(name)["subscribed"]
    print("PASS ", name, "bond resumed" if reconnect else "Secure Connections" if secure else "legacy",
          "and encrypted HID and battery reads")
    return connection, reports


async def exercise(arm, radio):
    tv = device.Device.with_hci("M60", hci.Address("C0:4C:55:4D:4F:0A"), arm, arm)
    tv.keystore = keys.MemoryKeyStore()
    await tv.power_on()
    print("PASS  Controller started through the guest")
    await scan(tv, radio)
    await attach(tv, radio, "broken")
    attached = {name: await attach(tv, radio, name) for name in DEFAULT}
    phone = await tv.connect(hci.Address(radio.status("phone")["address"]))
    assert len(tv.connections) == 5
    for name, (_, reports) in attached.items():
        radio.press(name)
        assert await asyncio.wait_for(reports.get(), 2) == FIXTURES[name].held
        radio.release(name)
        assert await asyncio.wait_for(reports.get(), 2) == FIXTURES[name].neutral
    print("PASS  Four concurrent HID input streams beside the phone link")
    for name, lost in (("keyboard", True), ("mouse", False)):
        connection, reports = attached[name]
        dropped = asyncio.get_running_loop().create_future()
        connection.once("disconnection", dropped.set_result)
        if lost:
            radio.press(name)
            assert await asyncio.wait_for(reports.get(), 2) == FIXTURES[name].held
        radio.withdraw(name, lost=lost)
        reason = await asyncio.wait_for(dropped, 2)
        assert reason == (0x08 if lost else 0x15)
        assert reports.empty() and not radio.status(name)["held"]
        assert len(tv.connections) == 4
        radio.advertise(name)
        attached[name] = await attach(tv, radio, name, reconnect=True)
        assert len(tv.connections) == 5
        _, fresh = attached[name]
        radio.press(name)
        assert await asyncio.wait_for(fresh.get(), 2) == FIXTURES[name].held
        radio.release(name)
        assert await asyncio.wait_for(fresh.get(), 2) == FIXTURES[name].neutral
        assert reports.empty()
    await phone.disconnect()
    for connection, _ in attached.values():
        await connection.disconnect()
    assert not tv.connections
    await tv.power_off()


async def check(board, radio, trial=exercise, expected_links=8):
    async with asyncio.timeout(12):
        while machine.read32(board.ram, 0x12000) != 0x600d:
            await asyncio.sleep(.02)
    with network.unchanged_usb(board.wifi) as baseline:
        assert baseline > 0
        arm = Arm(board)
        async with asyncio.TaskGroup() as tasks:
            pump = tasks.create_task(arm.pump())
            try:
                await asyncio.wait_for(trial(arm, radio), 50)
            finally:
                pump.cancel()
        print(f"PASS  ARM sent {arm.commands} HCI commands and {arm.data} ACL packets")
        stats = network.RADIO_OFFSET + network.RADIO.size
        links, drops = struct.unpack("<II", os.pread(board.wifi, 8, stats + 308))
        assert (links, drops) == (expected_links, expected_links), (links, drops)
        assert machine.read32(board.wifi, stats + 12) == 0  # HCI errors
    print(f"PASS  No whole-device reset after enumeration ({baseline})")


def main():
    if not __debug__:
        raise RuntimeError("Run with assertions enabled")
    radio = Radio(NAMES)
    with tempfile.TemporaryDirectory() as work, ExitStack() as stack:
        card = demo.create_card(Path(work), hci_test=True)
        board = machine.Machine(stack, card, radio=radio)
        asyncio.run(check(board, radio))


if __name__ == "__main__":
    main()
