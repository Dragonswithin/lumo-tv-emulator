# SPDX-License-Identifier: GPL-2.0-or-later
"""BR/EDR service discovery, control and interrupt channels on LocalLink."""

import asyncio
from contextlib import AsyncExitStack
from importlib.util import find_spec
import unittest

AVAILABLE = find_spec("hid_lab") is not None and find_spec("bumble") is not None
if AVAILABLE:
    import hid_lab
    from bumble import core, device, hid, keys, link, sdp
    from sim.classic_controller import ClassicController
    from sim.classic_hid import create, PAD_MAP


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's hid_lab and locked Bumble")
class ClassicHID(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.air = link.LocalLink()
        self.stack = await self.enterAsyncContext(AsyncExitStack())
        radio = ClassicController("TV", link=self.air, public_address="02:57:07:21:07:00")
        self.stack.callback(self.air.remove_controller, radio)
        self.stack.callback(radio.stop_inquiry)
        config = device.DeviceConfiguration(name="TV", classic_enabled=True, le_enabled=False, classic_sc_enabled=False)
        self.tv = device.Device.from_config_with_hci(config, radio, radio)
        self.tv.keystore = keys.MemoryKeyStore()
        self.host = hid.Host(self.tv)
        self.control, self.input, self.status = asyncio.Queue(), asyncio.Queue(), asyncio.Queue()
        self.host.on(self.host.EVENT_CONTROL_DATA, self.control.put_nowait)
        self.host.on(self.host.EVENT_INTERRUPT_DATA, self.input.put_nowait)
        self.host.on(self.host.EVENT_HANDSHAKE, self.status.put_nowait)
        await self.tv.power_on()
        self.stack.push_async_callback(self.tv.power_off)

    async def attach(self, accessory, keyboard):
        async with asyncio.timeout(5):
            connection = await self.tv.connect_classic(accessory.device.public_address)
            async with sdp.Client(connection) as client:
                records = await client.search_attributes([core.BT_HUMAN_INTERFACE_DEVICE_SERVICE],
                                                         [sdp.SDP_ALL_ATTRIBUTES_RANGE])
            record, = records
            fields = {item.id: item.value.value for item in record}
            self.assertEqual(fields[0x0004][0].value[1].value, 0x11)
            self.assertEqual(fields[0x000d][0].value[0].value[1].value, 0x13)
            self.assertEqual(fields[0x0202], 0x40 if keyboard else 8)
            descriptor, = fields[0x0206]
            kind, mapping = descriptor.value
            self.assertEqual(kind.value, 0x22)
            self.assertEqual(mapping.value, hid_lab.FIXTURES[0].report_map if keyboard else PAD_MAP)
            self.assertEqual(fields[0x020e], keyboard)
            await connection.authenticate()
            await connection.encrypt()
            await self.host.connect_control_channel()
            with self.assertRaises(ValueError):
                await accessory.send()
            await self.host.connect_interrupt_channel()
            return connection

    async def test_keyboard(self):
        keyboard = await create(self.air, self.stack, "keyboard")
        with self.assertRaises(ValueError):
            await keyboard.send()
        connection = await self.attach(keyboard, True)
        self.host.set_protocol(hid.Message.ProtocolMode.BOOT_PROTOCOL)
        self.assertEqual(await asyncio.wait_for(self.status.get(), 2), hid.Message.Handshake.SUCCESSFUL)
        self.host.get_protocol()
        self.assertEqual(await asyncio.wait_for(self.control.get(), 2), b"\xa0\0")
        await keyboard.send(keys=[4, 5], modifiers=2)
        self.assertEqual(await asyncio.wait_for(self.input.get(), 2), bytes.fromhex("a1 01 02 00 04 05 00 00 00 00"))
        for bad in ([1], [4, 4], [102], list(range(4, 11))):
            with self.assertRaises(ValueError):
                await keyboard.send(keys=bad)
        await connection.disconnect()
        connection = await self.attach(keyboard, True)
        self.host.get_protocol()
        self.assertEqual(await asyncio.wait_for(self.control.get(), 2), b"\xa0\x01")
        self.host.get_report(1, 1, 0)
        self.assertEqual(await asyncio.wait_for(self.control.get(), 2), b"\xa1\x01" + bytes(8))
        self.assertTrue(self.input.empty())
        await connection.disconnect()

    async def test_encryption_and_suspend(self):
        async with asyncio.timeout(5):
            keyboard = await create(self.air, self.stack, "keyboard")
            connection = await self.tv.connect_classic(keyboard.device.public_address)
            await self.host.connect_control_channel()
            await self.host.connect_interrupt_channel()
            # Opening both channels does not by itself authorize reports.
            self.host.get_report(1, 1, 0)
            self.assertEqual(await self.status.get(), hid.Message.Handshake.ERR_UNSUPPORTED_REQUEST)
            with self.assertRaises(ValueError):
                await keyboard.send(keys=(4,))
            await connection.authenticate()
            await connection.encrypt()
            await keyboard.send(keys=(4,))
            self.assertEqual(await self.input.get(), b"\xa1\x01\0\0\x04" + bytes(5))
            self.host.suspend()
            self.host.get_report(1, 1, 0)
            self.assertEqual(await self.status.get(), hid.Message.Handshake.ERR_UNSUPPORTED_REQUEST)
            with self.assertRaises(ValueError):
                await keyboard.send(keys=(5,))
            self.host.exit_suspend()
            self.host.get_report(1, 1, 0)
            self.assertEqual(await self.control.get(), b"\xa1\x01" + bytes(8))
            self.assertTrue(self.input.empty())
            await connection.disconnect()

    async def test_pad(self):
        pad = await create(self.air, self.stack, "pad")
        connection = await self.attach(pad, False)
        self.host.set_protocol(hid.Message.ProtocolMode.BOOT_PROTOCOL)
        self.assertEqual(await asyncio.wait_for(self.status.get(), 2), hid.Message.Handshake.ERR_UNSUPPORTED_REQUEST)
        self.host.get_report(1, 2, 0)
        self.assertEqual(await asyncio.wait_for(self.status.get(), 2), hid.Message.Handshake.ERR_INVALID_REPORT_ID)
        for bad in (dict(left=(-1, 255)), dict(right=(1,)), dict(buttons=1 << 14), dict(dpad=9)):
            with self.assertRaises(ValueError):
                await pad.send(**bad)
        await pad.send(left=(0, 255), right=(32, 100), dpad=3, buttons=0x2002)
        expected = bytes.fromhex("a1 01 00 ff 20 64 23 00 02")
        self.assertEqual(await asyncio.wait_for(self.input.get(), 2), expected)
        self.host.get_report(1, 1, 0)
        self.assertEqual(await asyncio.wait_for(self.control.get(), 2), expected)
        self.host.get_report(1, 1, 3)
        self.assertEqual(await asyncio.wait_for(self.control.get(), 2), expected[:4])
        await pad.send()
        self.assertEqual(await asyncio.wait_for(self.input.get(), 2), bytes.fromhex("a1 01 80 80 80 80 08 00 00"))
        await connection.disconnect()
