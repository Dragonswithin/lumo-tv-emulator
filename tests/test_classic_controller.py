# SPDX-License-Identifier: GPL-2.0-or-later
"""Drive two offline controllers through Bumble hosts, including SSP and an existing bond."""
import asyncio
from contextlib import AsyncExitStack
from importlib.util import find_spec
from types import SimpleNamespace
import unittest
from unittest.mock import patch

AVAILABLE = find_spec("bumble") is not None
if AVAILABLE:
    from bumble import core, device, hci, keys, l2cap, link, pairing
    from sim.classic_controller import ClassicController


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's locked Bumble on PYTHONPATH")
class ClassicTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.air = link.LocalLink()
        self.stack = await self.enterAsyncContext(AsyncExitStack())
        self.tv, self.controller = await self.make_device(1)
        self.peer, self.remote = await self.make_device(2)
        self.numbers = []
        self.approve = True

        class Confirm(pairing.PairingDelegate):
            async def compare_numbers(delegate, number, digits):
                self.numbers.append((number, digits))
                return self.approve or delegate is remote

        tv, remote = [Confirm(Confirm.IoCapability.DISPLAY_OUTPUT_AND_YES_NO_INPUT) for _ in range(2)]
        self.tv.pairing_config_factory = lambda _: pairing.PairingConfig(delegate=tv)
        self.peer.pairing_config_factory = lambda _: pairing.PairingConfig(delegate=remote)

    async def make_device(self, i):
        radio = ClassicController(f"Lab {i}", link=self.air, public_address=f"02:4C:55:4D:4F:2{i}")
        self.stack.callback(self.air.remove_controller, radio)
        self.stack.callback(radio.stop_inquiry)
        config = device.DeviceConfiguration(name=f"Lab {i}", class_of_device=0x0540,
                                            address=hci.Address(f"C0:4C:55:4D:4F:2{i}"),
                                            classic_enabled=True, classic_sc_enabled=False)
        dev = device.Device.from_config_with_hci(config, radio, radio)
        dev.keystore = keys.MemoryKeyStore()
        await dev.power_on()
        self.stack.push_async_callback(dev.power_off)
        return dev, radio

    async def connect(self):
        return await asyncio.wait_for(self.tv.connect_classic(self.peer.public_address), 2)

    async def test_discovery(self):
        seen = asyncio.Queue()
        self.tv.on("inquiry_result", lambda *args: seen.put_nowait(args))
        await self.peer.set_discoverable(False)
        await self.tv.start_discovery(auto_restart=False)
        await asyncio.sleep(.05)
        self.assertTrue(seen.empty())
        await self.peer.set_discoverable(True)
        address, kind, data, rssi = await asyncio.wait_for(seen.get(), 2)
        await self.tv.stop_discovery()
        self.assertIsNone(self.controller.inquiry)
        self.assertEqual((address, kind, rssi), (self.peer.public_address, 0x0540, -32))
        self.assertEqual(data.get(core.AdvertisingData.COMPLETE_LOCAL_NAME), "Lab 2")
        self.assertEqual(await self.tv.request_remote_name(address), "Lab 2")
        await self.peer.set_connectable(False)
        with self.assertRaises(core.ConnectionError) as timeout:
            await self.connect()
        self.assertEqual(timeout.exception.error_code, hci.HCI_PAGE_TIMEOUT_ERROR)
        self.assertFalse(self.controller.classic_connections)

    async def test_inquiry_formats(self):
        # Exercise the wire formats used by hosts without extended inquiry.
        radio = ClassicController("Test", link=self.air, public_address="02:4C:55:4D:4F:20")
        self.stack.callback(self.air.remove_controller, radio)
        self.stack.callback(radio.stop_inquiry)
        packets = asyncio.Queue()
        radio.host = SimpleNamespace(on_packet=packets.put_nowait)
        await self.tv.set_discoverable(False)
        await self.peer.set_discoverable(True)

        async def event(kind):
            packet = hci.HCI_Packet.from_bytes(await asyncio.wait_for(packets.get(), 2))
            self.assertIsInstance(packet, kind)
            return packet

        for mode, kind in ((0, hci.HCI_Inquiry_Result_Event), (1, hci.HCI_Inquiry_Result_With_RSSI_Event)):
            radio.on_packet(bytes(hci.HCI_Write_Inquiry_Mode_Command(mode)))
            await event(hci.HCI_Command_Complete_Event)
            radio.on_packet(bytes(hci.HCI_Inquiry_Command(hci.HCI_GENERAL_INQUIRY_LAP, 1, 1)))
            status = await event(hci.HCI_Command_Status_Event)
            self.assertEqual(status.status, hci.HCI_SUCCESS)
            result = await event(kind)
            self.assertEqual(result.bd_addr[0], self.peer.public_address)
            self.assertEqual(result.class_of_device[0], 0x0540)
            await event(hci.HCI_Inquiry_Complete_Event)
            self.assertIsNone(radio.inquiry)

    async def test_bond(self):
        for _ in range(2):
            conn = await self.connect()
            features = await asyncio.wait_for(conn.get_remote_classic_features(), 2)
            self.assertTrue(features & hci.LmpFeatureMask.SECURE_SIMPLE_PAIRING_CONTROLLER_SUPPORT)
            self.assertFalse(features & hci.LmpFeatureMask.BR_EDR_NOT_SUPPORTED)
            self.assertFalse(conn.authenticated)
            await asyncio.wait_for(conn.authenticate(), 2)
            self.assertTrue(conn.authenticated)
            self.assertEqual(len(self.numbers), 2)  # no second prompt on reconnect
            self.assertEqual(self.numbers[0][1], 6)
            self.assertTrue(self.numbers[0] == self.numbers[1])
            await asyncio.wait_for(conn.encrypt(), 2)
            self.assertTrue(conn.is_encrypted)
            self.assertTrue(next(iter(self.peer.connections.values())).is_encrypted)
            size = await self.tv.send_sync_command(hci.HCI_Read_Encryption_Key_Size_Command(conn.handle))
            self.assertEqual(size.key_size, 16)
            await conn.disconnect()
            await asyncio.sleep(0)
            self.assertFalse(self.controller.encrypted)
            self.assertFalse(self.remote.encrypted)

        # Only the central remembers this bond now. Authentication must fail.
        await self.peer.keystore.delete(str(self.tv.public_address))
        conn = await self.connect()
        with self.assertRaises(hci.HCI_Error) as failure:
            await asyncio.wait_for(conn.authenticate(), 2)
        self.assertEqual(failure.exception.error_code, hci.HCI_PIN_OR_KEY_MISSING_ERROR)
        self.assertFalse(conn.authenticated)
        await conn.disconnect()

    async def test_disagree(self):
        self.approve = False
        conn = await self.connect()
        with self.assertRaises(hci.HCI_Error) as failure:
            await asyncio.wait_for(conn.authenticate(), 2)
        self.assertEqual(failure.exception.error_code, hci.HCI_AUTHENTICATION_FAILURE_ERROR)
        self.assertFalse(conn.authenticated)
        self.assertFalse(bool(await self.tv.keystore.get_all()))
        status = await self.tv.send_async_command(hci.HCI_Set_Connection_Encryption_Command(conn.handle, 1),
                                                  check_status=False)
        self.assertEqual(status, hci.HCI_COMMAND_DISALLOWED_ERROR)
        self.approve = True
        await asyncio.wait_for(conn.authenticate(), 2)
        self.assertTrue(conn.authenticated)
        self.assertEqual(len(self.numbers), 4)
        await conn.disconnect()

    async def test_buffers(self):
        for command, answer in ((hci.HCI_Read_Buffer_Size_Command(), "fd034008000100"),
                                (hci.HCI_LE_Read_Buffer_Size_Command(), "1b000f"),
                                (hci.HCI_LE_Read_Local_Supported_Features_Command(), "1f00000000000000")):
            self.assertEqual(bytes(await self.tv.send_sync_command(command)), bytes.fromhex("00" + answer))
        classic, le = self.tv.host.acl_packet_queue, self.tv.host.le_acl_packet_queue
        self.assertEqual((classic.max_packet_size, classic.max_in_flight), (1021, 8))
        self.assertEqual((le.max_packet_size, le.max_in_flight), (27, 15))

    async def test_acl_and_le(self):
        # Two links share one HCI transport. Verify their individual
        # packet sizes and boundary flags before host reassembly.
        le, _ = await self.make_device(3)
        await le.start_advertising()
        wireless = await asyncio.wait_for(self.tv.connect(le.random_address), 2)
        incoming = asyncio.Queue()
        spec = l2cap.ClassicChannelSpec(psm=0x1001, mtu=1024)
        self.peer.create_l2cap_server(spec, incoming.put_nowait)
        requests = []
        self.peer.host.on("connection_request", lambda *args: requests.append(args))
        conn = await self.connect()
        self.assertEqual(requests[0][:2], (self.tv.public_address, 0x0540))
        self.assertEqual(len(self.tv.connections), 2)
        credit = l2cap.LeCreditBasedChannelSpec(psm=0x80, mtu=1024, mps=1024)
        le.create_l2cap_server(credit, incoming.put_nowait)
        # Four bytes for the L2CAP header, two more for the LE SDU length.
        for connection, params, data, parts in (
                (conn, spec, bytes(range(256)) * 4, [1021, 7]),
                (wireless, credit, bytes(range(256)) * 2, [27] * 19 + [5])):
            channel = await asyncio.wait_for(connection.create_l2cap_channel(params), 2)
            received = asyncio.Queue()
            channel.sink = received.put_nowait
            sender = await asyncio.wait_for(incoming.get(), 2)
            with patch.object(self.controller, "send_hci_packet", wraps=self.controller.send_hci_packet) as send:
                sender.write(data)
                self.assertEqual(await asyncio.wait_for(received.get(), 2), data)
            fragments = [call.args[0] for call in send.call_args_list
                         if isinstance(call.args[0], hci.HCI_AclDataPacket)]
            self.assertEqual([p.data_total_length for p in fragments], parts)
            self.assertEqual([p.pb_flag for p in fragments], [2] + [1] * (len(parts) - 1))
            self.assertEqual({p.connection_handle for p in fragments}, {connection.handle})
            await channel.disconnect()
        await conn.disconnect()
        self.assertIn(wireless, self.tv.connections.values())
        await wireless.disconnect()
