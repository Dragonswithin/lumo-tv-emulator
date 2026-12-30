# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the synthetic devices with a central on the same in-memory link.

Run with the sibling Lumo TV's home and sources/phone on PYTHONPATH.
"""
import asyncio
from contextlib import AsyncExitStack
from importlib.util import find_spec
import unittest

AVAILABLE = find_spec("hid_lab") is not None and find_spec("bumble") is not None
if AVAILABLE:
    import hid_lab
    from bumble import att, core, device, gatt, link, smp
    from sim.le_accessories import Accessories, DEFAULT, NAMES, FIXTURES
    from sim.le_radio import _Controller


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's hid_lab and locked Bumble")
class AccessoryTest(unittest.IsolatedAsyncioTestCase):
    async def test_bulk_waits_for_encryption_change(self):
        """Polling ACL before interrupt must never deliver protected data early."""
        class Bus:
            def __init__(self):
                self.packets = []
                self.read = False

            def take(self, epoch):
                return b""

            def send(self, epoch, packet):
                self.packets.append(packet)
                return True

            def events_read(self):
                return self.read

        bus = Bus()
        tv = _Controller(link.LocalLink())
        status = bytes.fromhex("04 0f 04 00 01 19 20")
        change = bytes.fromhex("04 08 04 00 01 00 01")
        acl = bytes.fromhex("02 01 20 04 00 00 00 04 00")
        for packet in (status, change, acl):
            tv.on_packet(packet)
        tv.transfer(bus, 1)
        tv.transfer(bus, 1)
        self.assertEqual(bus.packets, [status, change])
        bus.read = True
        tv.transfer(bus, 1)
        self.assertEqual(bus.packets, [status, change, acl])

    async def setup_lab(self, *, secure=True):
        air = link.LocalLink()
        self.addCleanup(self.assertFalse, air.controllers)
        stack = await self.enterAsyncContext(AsyncExitStack())
        self.tv = await hid_lab.virtual_device(air, 10, stack)
        self.lab = await Accessories.create(air, stack, secure=secure)

    async def test_scan_and_discovery_phone(self):
        await self.setup_lab()
        found = {}
        ready = asyncio.Event()

        def seen(ad):
            found[str(ad.address)] = ad.data_bytes
            if len(found) == len(NAMES):
                ready.set()

        self.tv.on("advertisement", seen)
        await self.tv.start_scanning(legacy=True, active=False)
        for name in NAMES:
            await self.lab.advertise(name)
        await asyncio.wait_for(ready.wait(), 3)
        await self.tv.stop_scanning()
        for name in NAMES[:-1]:
            ad = found[self.lab.status(name)["address"]]
            self.assertIn(bytes.fromhex("05 03 12 18 0f 18"), ad)
            self.assertTrue(ad.endswith(f"Lab {name}".encode()))
        self.assertEqual(found["C2:57:07:21:00:02"], bytes.fromhex("02 01 06 07 ff 58 00 c1 11 46 00"))
        connection = await self.tv.connect(self.lab.devices["phone"].random_address)
        peer = device.Peer(connection)
        await peer.discover_all()
        service, = peer.services
        self.assertEqual(bytes(service.uuid), bytes.fromhex("a82eed9b10f8f6915d4bc1cba5dba369"))
        c0, c255 = service.characteristics
        descriptor, = c0.descriptors
        self.assertEqual((service.handle, c0.handle, descriptor.handle, c255.handle), (1, 3, 4, 6))
        self.assertEqual((int(c0.properties), int(c255.properties)), (0x1a, 0x0c))
        for attribute in (c0, descriptor, c255):
            with self.assertRaises(att.ATT_Error) as refused:
                await attribute.read_value()
            self.assertEqual(refused.exception.error_code, att.ATT_READ_NOT_PERMITTED_ERROR)
            with self.assertRaises(att.ATT_Error) as refused:
                await attribute.write_value(b"\x01\0", with_response=True)
            self.assertEqual(refused.exception.error_code, att.ATT_WRITE_NOT_PERMITTED_ERROR)
        with self.assertRaises(att.ATT_Error):
            await peer.write_value(service.handle, b"\0", with_response=True)
        with self.assertLogs("bumble.smp", level="WARNING"), self.assertRaises(core.ProtocolError) as refused:
            await asyncio.wait_for(connection.pair(), 2)
        self.assertEqual(refused.exception.error_code, smp.SMP_PAIRING_NOT_SUPPORTED_ERROR)
        self.assertFalse(self.lab.status("phone")["bonded"])

    async def test_reject_only_the_first_saved_bond(self):
        from bumble import hci

        air = link.LocalLink()
        self.addCleanup(self.assertFalse, air.controllers)
        stack = await self.enterAsyncContext(AsyncExitStack())
        tv = await hid_lab.virtual_device(air, 10, stack)
        name = "xbox-old-bond"
        lab = await Accessories.create(air, stack, models=(name,))
        self.assertNotIn("xbox", lab.devices)
        address = lab.devices[name].random_address
        async with asyncio.timeout(5):
            for step in ("pair", "reject", "pair", "resume"):
                await lab.advertise(name)
                self.assertEqual(lab.status(name)["bonded"], step == "resume")
                connection = await tv.connect(address)
                if step == "reject":
                    with self.assertRaises(hci.HCI_Error) as error:
                        await connection.encrypt()
                    self.assertEqual(error.exception.error_code, hci.HCI_PIN_OR_KEY_MISSING_ERROR)
                    self.assertIsNotNone(await tv.keystore.get(str(address)))
                    await tv.keystore.delete(str(address))
                elif step == "pair":
                    await connection.pair()
                else:
                    await connection.encrypt()
                self.assertEqual(connection.is_encrypted, step != "reject")
                await lab.withdraw(name)
        self.assertEqual(lab.status(name)["peak_links_per_minute"], 4)

    async def attach(self, name, *, secure=True, reconnect=False):
        await self.lab.advertise(name)
        connection = await self.tv.connect(self.lab.devices[name].random_address)
        peer = device.Peer(connection)
        await peer.discover_all()
        service, = peer.get_services_by_uuid(gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE)
        report, = service.get_characteristics_by_uuid(gatt.GATT_REPORT_CHARACTERISTIC)
        mapping, = service.get_characteristics_by_uuid(gatt.GATT_REPORT_MAP_CHARACTERISTIC)
        with self.assertRaises(att.ATT_Error) as refused:
            await mapping.read_value()
        self.assertEqual(refused.exception.error_code, att.ATT_INSUFFICIENT_ENCRYPTION_ERROR)
        with self.assertRaises(ValueError):
            await self.lab.press(name)
        if reconnect:
            await connection.encrypt()
        else:
            await connection.pair()
            self.assertEqual(connection.sc, secure)
        self.assertTrue(connection.is_encrypted)
        with self.assertRaises(att.ATT_Error):
            await mapping.write_value(b"\0", with_response=True)
        self.assertEqual(await mapping.read_value(), FIXTURES[name].report_map)
        ref, = [d for d in report.descriptors if d.type == gatt.GATT_REPORT_REFERENCE_DESCRIPTOR]
        self.assertEqual(await ref.read_value(), b"\x01\x01")
        self.assertEqual(await report.read_value(), FIXTURES[name].neutral)
        queue = asyncio.Queue()
        await peer.subscribe(report, queue.put_nowait)
        self.assertTrue(self.lab.status(name)["subscribed"])
        self.assertTrue(self.lab.status(name)["bonded"])
        return connection, queue, peer

    async def test_four_devices_and_phone(self):
        await self.setup_lab()
        attached = {name: await self.attach(name) for name in DEFAULT}
        await self.tv.start_advertising()
        await self.lab.devices["phone"].connect(self.tv.random_address)
        self.assertEqual(len(self.tv.connections), 5)
        for i, (name, (_, reports, peer)) in enumerate(attached.items()):
            service, = peer.get_services_by_uuid(gatt.GATT_BATTERY_SERVICE)
            level, = service.get_characteristics_by_uuid(gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC)
            self.assertEqual(await level.read_value(), bytes([90 - i * 5]))
            levels = asyncio.Queue()
            await peer.subscribe(level, levels.put_nowait)
            await self.lab.set_battery(name, 13)
            self.assertEqual(await asyncio.wait_for(levels.get(), 2), b"\r")
            await self.lab.press(name)
            self.assertEqual(await asyncio.wait_for(reports.get(), 2), FIXTURES[name].held)
            await self.lab.release(name)
            self.assertEqual(await asyncio.wait_for(reports.get(), 2), FIXTURES[name].neutral)
            self.assertTrue(reports.empty())
        self.assertEqual(FIXTURES["remote"].held, b"\xcd\0")

    async def test_loss_and_wake(self):
        await self.setup_lab()
        connection, reports, _ = await self.attach("keyboard")
        await self.lab.press("keyboard")
        self.assertEqual(await asyncio.wait_for(reports.get(), 2), hid_lab.FIXTURES[0].held)
        self.assertTrue(self.lab.status("keyboard")["held"])
        dropped = asyncio.get_running_loop().create_future()
        connection.once("disconnection", dropped.set_result)
        await self.lab.withdraw("keyboard", lost=True)
        self.assertEqual(await asyncio.wait_for(dropped, 2), 0x08)
        for field in ("connected", "held", "advertising", "subscribed"):
            self.assertFalse(self.lab.status("keyboard")[field])
        self.assertTrue(reports.empty())
        connection, new_reports, _ = await self.attach("keyboard", reconnect=True)
        await self.lab.release("keyboard")
        self.assertEqual(await asyncio.wait_for(new_reports.get(), 2), bytes(8))
        self.assertTrue(reports.empty())
        slept = asyncio.get_running_loop().create_future()
        connection.once("disconnection", slept.set_result)
        await self.lab.withdraw("keyboard")
        self.assertEqual(await asyncio.wait_for(slept, 2), 0x15)
        self.assertFalse(self.tv.connections)
        await self.attach("keyboard", reconnect=True)

    async def test_legacy_and_bad_map(self):
        await self.setup_lab(secure=False)
        await self.attach("remote", secure=False)
        await self.lab.withdraw("remote")
        await self.attach("remote", secure=False, reconnect=True)
        await self.attach("broken", secure=False)
        self.assertEqual(FIXTURES["broken"].report_map, bytes.fromhex("05 01 09 06 a1 01 85"))
        self.assertEqual(FIXTURES["broken"].held, FIXTURES["keyboard"].held)
