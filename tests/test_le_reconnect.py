# SPDX-License-Identifier: GPL-2.0-or-later
"""Reconnect through the memory-only LE lab with a simulated monotonic clock."""
import asyncio
from contextlib import AsyncExitStack
from importlib.util import find_spec
import unittest
from unittest.mock import patch

AVAILABLE = find_spec("bumble") is not None and find_spec("hid_lab") is not None
if AVAILABLE:
    import hid_lab
    from bumble import hci, link
    from sim.le_accessories import Accessories
    from sim.le_reconnect import Audit, Host, Observer, REJECTED


WEEK = 7 * 24 * 60 * 60


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's hid_lab and locked Bumble")
class Reconnect(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        air = link.LocalLink()
        self.addCleanup(self.assertFalse, air.controllers)
        stack = await self.enterAsyncContext(AsyncExitStack())
        self.tv = await hid_lab.virtual_device(air, 10, stack)
        self.lab = await Accessories.create(air, stack)
        self.peer = self.lab.devices["gamepad"]
        self.address = self.peer.random_address
        self.now = 0
        self.notices = []
        self.host = Host(self.tv, self.address, self.notices.append, clock=self.clock)
        self.seen = Observer(self.tv, self.address, clock=self.clock)
        async with asyncio.timeout(5):
            await self.lab.advertise("gamepad")
            link_to_pad = await self.tv.connect(self.address)
            await link_to_pad.pair()
            self.assertTrue(link_to_pad.is_encrypted)
            await self.lab.withdraw("gamepad")
        self.assertTrue(await self.host.bonded())
        self.assertTrue(self.lab.status("gamepad")["bonded"])

    def clock(self):
        return self.now

    async def test_guest_keeps_rejected_bond_until_forget(self):
        # Only the simulated peripheral lost its state.
        await self.peer.keystore.delete_all()
        await self.lab.advertise("gamepad")
        self.assertFalse(self.lab.status("gamepad")["bonded"])
        self.now = WEEK
        store = self.tv.keystore
        bond = await store.get(str(self.address))
        with patch.object(store, "delete", wraps=store.delete) as remove:
            with self.seen:
                async with asyncio.timeout(5):
                    self.assertIsNone(await self.host.reconnect())
                    self.assertFalse(self.tv.connections)
                    await self.lab.advertise("gamepad")
                    for delay in (0, 1, 60, WEEK):
                        self.now += delay
                        self.assertIsNone(await self.host.reconnect())
                self.assertEqual((self.seen.attempts, self.seen.peak), (1, 1))
                self.assertEqual(self.notices, [REJECTED])
                await self.seen.check_rejection(self.notices)
            remove.assert_not_awaited()
            self.assertTrue(await store.get(str(self.address)) is bond)
            await self.host.forget()
            remove.assert_awaited_once_with(str(self.address))
        self.assertFalse(await self.host.bonded())
        self.assertIsNone(await self.host.reconnect())
        self.assertIsNone(self.tv.host.snooper)

    async def test_rolling_limit_and_week_away(self):
        async with asyncio.timeout(8):
            with self.seen:
                for self.now, allowed in ((58, True), (59, True), (60, True), (61, False),
                                          (117.99, False), (118, True), (WEEK + 118, True)):
                    await self.lab.advertise("gamepad")
                    conn = await self.host.reconnect()
                    self.assertEqual(conn is not None, allowed)
                    if conn:
                        self.assertTrue(conn.is_encrypted)
                        await self.lab.withdraw("gamepad")
            self.assertEqual((self.seen.attempts, self.seen.peak), (5, 3))
            self.seen.audit.check_limit()
            self.assertEqual(self.notices, [])

    async def test_observer_catches_silent_client_and_retry(self):
        # Deliberately bypass Host. This independent client drops the link
        # quietly and then starts another attempt with the rejected bond.
        await self.peer.keystore.delete_all()
        async with asyncio.timeout(5):
            with self.seen:
                for attempt in range(2):
                    await self.lab.advertise("gamepad")
                    conn = await self.tv.connect(self.address)
                    with self.assertRaises(hci.HCI_Error) as error:
                        await conn.encrypt()
                    self.assertEqual(error.exception.error_code, hci.HCI_PIN_OR_KEY_MISSING_ERROR)
                    await self.lab.withdraw("gamepad")
                    if not attempt:
                        with self.assertRaisesRegex(AssertionError, "one notice"):
                            await self.seen.check_rejection([])
                with self.assertRaisesRegex(AssertionError, "retried"):
                    await self.seen.check_rejection([REJECTED])
        self.assertTrue(await self.host.bonded())


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's hid_lab and locked Bumble")
class ExternalAudit(unittest.TestCase):
    def test_external_attempts_across_a_minute_boundary(self):
        audit = Audit(clock=lambda: now)
        for now in (59, 60, 61, 62):
            audit.attempt()
        self.assertEqual(audit.peak, 4)
        with self.assertRaisesRegex(AssertionError, "4 reconnect attempts"):
            audit.check_limit()

    def test_unexpected_removal(self):
        audit = Audit()
        audit.attempt()
        audit.reject()
        with self.assertRaisesRegex(AssertionError, "removed the bond"):
            audit.check_rejection([REJECTED], bonded=False)
