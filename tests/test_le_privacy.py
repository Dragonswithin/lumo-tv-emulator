# SPDX-License-Identifier: GPL-2.0-or-later
"""Use the locked Bumble hosts on a private LocalLink, with no HCI hardware."""

import asyncio
from contextlib import AsyncExitStack
from importlib.util import find_spec
import unittest

AVAILABLE = find_spec("hid_lab") is not None and find_spec("bumble") is not None
if AVAILABLE:
    import hid_lab
    from bumble import core, gatt, link, pairing, smp
    from sim import le_privacy as privacy
    from sim.le_accessories import APPEARANCE, PERM, PROP, _setup


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's hid_lab and locked Bumble")
class PrivacyTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.air = link.LocalLink()
        self.addCleanup(self.assertFalse, self.air.controllers)
        self.stack = await self.enterAsyncContext(AsyncExitStack())
        self.tv = await hid_lab.virtual_device(self.air, 10, self.stack)
        self.display = asyncio.Queue()

        class Display(pairing.PairingDelegate):
            async def display_number(delegate, number, digits):
                self.display.put_nowait(f"{number:0{digits}d}")

        screen = Display(Display.IoCapability.DISPLAY_OUTPUT_ONLY)
        self.tv.pairing_config_factory = lambda _: pairing.PairingConfig(
            delegate=screen, identity_address_type=pairing.PairingConfig.AddressType.RANDOM)

    async def fixture(self, name, secure=True):
        index = ("mx-keyboard", "mx-mouse").index(name)
        accessory = await hid_lab.Accessory.create(self.air, self.stack, index, hid_lab.FIXTURES[index])
        battery = gatt.Characteristic(gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC, PROP.READ | PROP.NOTIFY,
                                      PERM.READABLE | PERM.READ_REQUIRES_ENCRYPTION, b"\x50")
        _setup(accessory, name, APPEARANCE[index], secure, battery)
        dev = accessory.peripheral
        identity = dev.static_address
        await privacy.configure(dev, name, secure)
        self.assertEqual(identity, dev.static_address)
        self.assertTrue(dev.static_address.is_static)
        self.assertTrue(dev.random_address.is_resolvable)
        self.assertFalse(privacy.waiting(dev))
        return dev

    async def discover(self, dev):
        results = asyncio.Queue()
        self.tv.on("advertisement", results.put_nowait)
        await self.tv.start_scanning(legacy=True, active=False)
        try:
            await dev.start_advertising(scan_response_data=b"", advertising_interval_min=100,
                                        advertising_interval_max=100)
            ad = await asyncio.wait_for(results.get(), 2)
            self.assertEqual(ad.data_bytes, dev.advertising_data)
            self.assertEqual(ad.address, dev.random_address)
            return ad.address
        finally:
            await self.tv.stop_scanning()
            self.tv.remove_listener("advertisement", results.put_nowait)

    async def disconnect(self, connection):
        await connection.disconnect()
        await asyncio.sleep(0)

    async def pair_keyboard(self, dev, connection, *, reject=False):
        async with asyncio.timeout(3):
            task = asyncio.create_task(connection.pair())
            digits = await self.display.get()
            while not privacy.waiting(dev):
                await asyncio.sleep(.001)
            self.assertFalse(connection.is_encrypted)
            for invalid in ("", "12345", "1234567", "１２３４５６", "1234 5", 123456):
                with self.assertRaises(ValueError):
                    await privacy.enter_passkey(dev, invalid)
            if reject:
                digits = f"{(int(digits) + 1) % 1000000:06d}"
            await privacy.enter_passkey(dev, digits)
            self.assertFalse(privacy.waiting(dev))
            with self.assertRaises(ValueError):
                await privacy.enter_passkey(dev, digits)
            await task

    async def reconnect(self, dev):
        before, identity = dev.random_address, dev.static_address
        after = await privacy.rotate(dev)
        self.assertNotEqual(after, before)
        self.assertTrue(after.is_resolvable)
        self.assertEqual(self.tv.address_resolver.resolve(after), identity)
        self.assertEqual(await self.discover(dev), after)
        # A central which remembers only the identity should find the
        # new advertisement and encrypt with its original in-memory bond.
        connection = await asyncio.wait_for(self.tv.connect(identity), 3)
        self.assertEqual(connection.peer_address, identity)
        self.assertEqual(connection.peer_resolvable_address, after)
        self.assertFalse(connection.is_encrypted)
        await asyncio.wait_for(connection.encrypt(), 2)
        self.assertTrue(connection.is_encrypted)
        self.assertFalse(privacy.waiting(dev))
        self.assertTrue(self.display.empty())
        await self.disconnect(connection)

    async def test_keyboard_passkey_and_bond_after_rotation(self):
        dev = await self.fixture("mx-keyboard")
        first = await self.discover(dev)
        with self.assertRaises(ValueError):
            await privacy.rotate(dev)
        connection = await asyncio.wait_for(self.tv.connect(first), 2)
        with self.assertRaises(ValueError):
            await privacy.rotate(dev)
        await self.pair_keyboard(dev, connection)
        self.assertTrue(connection.is_encrypted and connection.sc)
        self.assertEqual(connection.peer_address, dev.static_address)
        self.assertEqual(connection.peer_resolvable_address, first)
        bond = await self.tv.keystore.get(str(dev.static_address))
        self.assertTrue(bond.ltk.authenticated)
        await self.disconnect(connection)
        await self.reconnect(dev)
        self.assertTrue(await self.tv.keystore.get(str(dev.static_address)) is bond)

    async def test_mouse_just_works_and_distinct_identities(self):
        keyboard = await self.fixture("mx-keyboard")
        mouse = await self.fixture("mx-mouse")
        with self.assertRaises(ValueError):
            await privacy.enter_passkey(mouse, "000000")
        connection = await asyncio.wait_for(self.tv.connect(await self.discover(mouse)), 2)
        await asyncio.wait_for(connection.pair(), 2)
        self.assertTrue(connection.is_encrypted and connection.sc)
        self.assertFalse((await self.tv.keystore.get(str(mouse.static_address))).ltk.authenticated)
        self.assertIsNone(self.tv.address_resolver.resolve(keyboard.random_address))
        self.assertTrue(self.display.empty())
        await self.disconnect(connection)
        await self.reconnect(mouse)

    async def test_legacy_keyboard(self):
        dev = await self.fixture("mx-keyboard", secure=False)
        connection = await asyncio.wait_for(self.tv.connect(await self.discover(dev)), 2)
        await self.pair_keyboard(dev, connection)
        self.assertTrue(connection.is_encrypted)
        self.assertFalse(connection.sc)
        await self.disconnect(connection)
        await self.reconnect(dev)

    async def test_legacy_keyboard_requires_display(self):
        dev = await self.fixture("mx-keyboard", secure=False)
        self.tv.pairing_config_factory = lambda _: pairing.PairingConfig(sc=False, mitm=False)
        connection = await asyncio.wait_for(self.tv.connect(await self.discover(dev)), 2)
        with self.assertLogs("bumble.smp", level="WARNING"), self.assertRaises(core.ProtocolError) as failure:
            await asyncio.wait_for(connection.pair(), 2)
        self.assertEqual(failure.exception.error_code, smp.ErrorCode.AUTHENTICATION_REQUIREMENTS)
        self.assertFalse(connection.is_encrypted)
        self.assertFalse(bool(dev.keystore.all_keys or self.tv.keystore.all_keys))
        await self.disconnect(connection)

    async def test_wrong_passkey_leaves_no_bond(self):
        dev = await self.fixture("mx-keyboard")
        connection = await asyncio.wait_for(self.tv.connect(await self.discover(dev)), 2)
        with self.assertLogs("bumble.smp", level="WARNING"), self.assertRaises(core.ProtocolError):
            await self.pair_keyboard(dev, connection, reject=True)
        self.assertFalse(connection.is_encrypted)
        self.assertFalse(bool(dev.keystore.all_keys or self.tv.keystore.all_keys))
        await self.disconnect(connection)
