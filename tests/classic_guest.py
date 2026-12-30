# SPDX-License-Identifier: GPL-2.0-or-later
"""Classic and LE at once over the virtual combo module's real ARM USB path."""

import asyncio
from contextlib import ExitStack
from pathlib import Path
import tempfile

from bumble import core, device, hci, hid, keys, sdp

from sim import demo, machine
from sim.le_radio import CLASSIC, Radio
from tests.le_guest import check
from tests.test_classic_audio import stream_clip


async def discover(tv, radio):
    addresses = {hci.Address(radio.classic_status(name)["address"], hci.Address.PUBLIC_DEVICE_ADDRESS): name
                 for name in CLASSIC}
    results = asyncio.Queue()
    tv.on("inquiry_result", lambda *args: results.put_nowait(args))
    radio.classic_discoverable("pad", False)
    await tv.start_discovery(auto_restart=False)
    found = {}
    try:
        while len(found) < len(CLASSIC):
            address, kind, data, _ = await asyncio.wait_for(results.get(), 4)
            name = addresses[address]
            assert name != "pad" or len(found) == 2
            assert kind == {"keyboard": 0x0540, "pad": 0x0508, "headphones": 0x240418}[name]
            found[name] = (address, data.get(core.AdvertisingData.COMPLETE_LOCAL_NAME))
            if len(found) == 2:
                radio.classic_discoverable("pad", True)
    finally:
        await tv.stop_discovery()
    for address, label in found.values():
        assert label and await tv.request_remote_name(address) == label
    print("PASS  Inquiry, discoverability, class and remote names through ARM USB")
    return {name: address for name, (address, _) in found.items()}


async def exercise(arm, radio):
    config = device.DeviceConfiguration(name="M60", address=hci.Address("C0:4C:55:4D:4F:0A"),
                                        classic_enabled=True, classic_sc_enabled=False)
    tv = device.Device.from_config_with_hci(config, arm, arm)
    tv.keystore = keys.MemoryKeyStore()
    host = hid.Host(tv)
    reports = asyncio.Queue()
    host.on(host.EVENT_INTERRUPT_DATA, reports.put_nowait)
    await tv.power_on()
    classic, le = tv.host.acl_packet_queue, tv.host.le_acl_packet_queue
    assert (classic.max_packet_size, classic.max_in_flight) == (1021, 8)
    assert (le.max_packet_size, le.max_in_flight) == (27, 15)
    for command in (hci.HCI_LE_Set_Address_Resolution_Enable_Command(0),
                    hci.HCI_LE_Set_Resolvable_Private_Address_Timeout_Command(900)):
        assert not tv.host.supports_command(command.op_code)
        reply = await tv.send_sync_command_raw(command)
        assert reply.return_parameters.status == hci.HCI_ErrorCode.UNKNOWN_HCI_COMMAND_ERROR
    print("PASS  Separate measured ACL pools and Unknown HCI Command for 202d and 202e")
    addresses = await discover(tv, radio)
    phone = await tv.connect(hci.Address(radio.status("phone")["address"]))

    async def pair(name):
        conn = await tv.connect_classic(addresses[name])
        await conn.authenticate()
        await conn.encrypt()
        assert conn.authenticated and conn.is_encrypted
        state = radio.classic_status(name)
        assert state["connected"] and state["encrypted"] and state["bonded"]
        return conn

    connections = []
    for name in ("keyboard", "pad"):
        conn = await pair(name)
        connections.append(conn)
        async with sdp.Client(conn) as client:
            assert await client.search_services([core.BT_HUMAN_INTERFACE_DEVICE_SERVICE])
        await host.connect_control_channel()
        await host.connect_interrupt_channel()
        # The final configure response still has to cross the bulk OUT
        # endpoint before the peripheral can send an input report.
        async with asyncio.timeout(3):
            while not radio.classic_status(name)["ready"]:
                await asyncio.sleep(.01)
        print(f"PASS  {name} paired, control and interrupt channels open")
    headphones = await pair("headphones")
    assert len(tv.connections) == 4
    print("PASS  Three simultaneous SSP links beside the LE phone")
    radio.classic_input("keyboard", keys=(4,), modifiers=2)
    assert await reports.get() == bytes.fromhex("a1 01 02 00 04 00 00 00 00 00")
    radio.classic_input("pad", left=(0, 255), right=(32, 100), dpad=3, buttons=0x2002)
    assert await reports.get() == bytes.fromhex("a1 01 00 ff 20 64 23 00 02")
    radio.classic_input("keyboard")
    assert await reports.get() == b"\xa1\x01" + bytes(8)
    radio.classic_input("pad")
    assert await reports.get() == bytes.fromhex("a1 01 80 80 80 80 08 00 00")
    print("PASS  Classic HID keyboard and two-stick pad, press and release")
    expected = await stream_clip(headphones)
    assert arm.largest_acl == 1021, arm.largest_acl
    status = radio.classic_status("headphones")
    assert {k: status[k] for k in expected} == expected, status
    assert not status["streaming"]
    print(f"PASS  A2DP received {status['frames']} SBC frames, {status['samples']} stereo samples, no gaps")
    for conn in [headphones, *connections]:
        await conn.disconnect()
    keyboard = await pair("keyboard")
    await keyboard.disconnect()
    await phone.disconnect()
    assert not tv.connections
    await tv.power_off()
    print("PASS  Bonded keyboard reconnect and clean disconnect")


def main():
    if not __debug__:
        raise RuntimeError("Run with assertions enabled")
    radio = Radio(("phone",), classic=CLASSIC)
    with tempfile.TemporaryDirectory() as work, ExitStack() as stack:
        card = demo.create_card(Path(work), hci_test=True)
        board = machine.Machine(stack, card, radio=radio)
        asyncio.run(check(board, radio, exercise, 5, expected_errors=2))


if __name__ == "__main__":
    main()
