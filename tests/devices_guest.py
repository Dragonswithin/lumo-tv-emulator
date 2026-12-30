# SPDX-License-Identifier: GPL-2.0-or-later
"""Three LE input devices and a controller with stale pairing, over ARM USB."""

import asyncio
from contextlib import ExitStack
from pathlib import Path
import struct
import tempfile

import hid_lab
from bumble import device, gatt, hci, keys, pairing

from sim import demo, machine
from sim.le_accessories import MX, XBOX
from sim.le_radio import Radio
from sim.le_reconnect import Host, Observer
from tests.le_guest import check, scan
from tests.test_le_gamepad import decode


PRODUCTS = {"mx-keyboard": (0x046d, 0xb366), "mx-mouse": (0x046d, 0xb034),
            "xbox": (0x045e, 0x0b13), "xbox-old-bond": (0x045e, 0x0b13)}
NAMES = (*PRODUCTS, "phone")
WEEK = 7 * 86400


class Display(pairing.PairingDelegate):
    def __init__(self):
        super().__init__(self.IoCapability.DISPLAY_OUTPUT_ONLY)
        self.prompts = asyncio.Queue()

    async def display_number(self, number, digits):
        self.prompts.put_nowait(f"{number:0{digits}d}")


def address(radio, name):
    return hci.Address(radio.status(name)["address"])


async def pair(tv, radio, name, screen):
    connection = await tv.connect(address(radio, name))
    if name == "mx-keyboard":
        async with asyncio.timeout(10), asyncio.TaskGroup() as tasks:
            tasks.create_task(connection.pair())
            digits = await screen.prompts.get()
            while not radio.status(name)["waiting_for_passkey"]:
                await asyncio.sleep(.01)
            radio.enter_passkey(digits)
    else:
        await connection.pair()
    assert screen.prompts.empty() and connection.sc and connection.is_encrypted
    bond = await tv.keystore.get(str(connection.peer_address))
    assert bond.ltk.authenticated == (name == "mx-keyboard")
    return connection


async def exercise_input(radio, name, connection):
    peer = device.Peer(connection)
    await peer.discover_all()
    info, = peer.get_services_by_uuid(gatt.GATT_DEVICE_INFORMATION_SERVICE)
    pnp, = info.get_characteristics_by_uuid(gatt.GATT_PNP_ID_CHARACTERISTIC)
    source, vendor, product, version = struct.unpack("<BHHH", await pnp.read_value())
    assert (source, vendor, product, version) == (2, *PRODUCTS[name], 0)
    battery, = peer.get_services_by_uuid(gatt.GATT_BATTERY_SERVICE)
    level, = battery.get_characteristics_by_uuid(gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC)
    percent, = await level.read_value()
    assert percent == radio.status(name)["battery"]
    levels = asyncio.Queue()
    await peer.subscribe(level, levels.put_nowait)
    radio.set_battery(name, 67)
    assert await asyncio.wait_for(levels.get(), 2) == bytes([67])
    assert await level.read_value() == bytes([67])

    service, = peer.get_services_by_uuid(gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE)
    mapping, = service.get_characteristics_by_uuid(gatt.GATT_REPORT_MAP_CHARACTERISTIC)
    report_map = await mapping.read_value()
    report, = service.get_characteristics_by_uuid(gatt.GATT_REPORT_CHARACTERISTIC)
    ref, = [d for d in report.descriptors if d.type == gatt.GATT_REPORT_REFERENCE_DESCRIPTOR]
    assert await ref.read_value() == b"\x01\x01"
    neutral = await report.read_value()
    reports = asyncio.Queue()
    await peer.subscribe(report, reports.put_nowait)
    if name in XBOX:
        state = dict(sticks=(111, 65432, 432, 50123), triggers=(231, 910), buttons=0x4001, hat=6, share=True)
        radio.xbox_input(name, **state)
        payload = await asyncio.wait_for(reports.get(), 2)
        assert decode(report_map, payload) == state
        assert not decode(report_map, neutral)["share"]
    else:
        expected = hid_lab.FIXTURES[MX.index(name)]
        assert (report_map, neutral) == (expected.report_map, expected.neutral)
        radio.press(name)
        assert await asyncio.wait_for(reports.get(), 2) == expected.held
    radio.release(name)
    assert await asyncio.wait_for(reports.get(), 2) == neutral
    print(f"PASS  {name} {vendor:04x}:{product:04x} battery {percent}% → 67%, encrypted HID input and release")
    return report_map


async def disconnect(radio, name, connection):
    await connection.disconnect()
    async with asyncio.timeout(2):
        while radio.status(name)["connected"]:
            await asyncio.sleep(.01)


async def reconnect_pad(tv, radio, name, connection, screen):
    notices = []
    now = 0
    peer = connection.peer_address
    host = Host(tv, peer, notices.append, clock=lambda: now)
    await disconnect(radio, name, connection)
    now += WEEK
    assert await host.bonded()
    radio.advertise(name)
    if name == "xbox-old-bond":
        assert not radio.status(name)["bonded"]
        with Observer(tv, peer, clock=lambda: now) as observer:
            assert await host.reconnect() is None
            radio.advertise(name)
            for delay in (0, 1, 60, WEEK):
                now += delay
                assert await host.reconnect() is None
            assert observer.attempts == observer.peak == 1
            await observer.check_rejection(notices)
        print("PASS ", notices[0])
        await host.forget()
        assert not await host.bonded()
        fresh = await pair(tv, radio, name, screen)
        await disconnect(radio, name, fresh)
        radio.advertise(name)
    else:
        assert radio.status(name)["bonded"]
        # Three actual connects straddle a minute boundary. A fourth
        # request must be suppressed until the oldest attempt expires.
        with Observer(tv, peer, clock=lambda: now) as observer:
            for second in (58, 59, 60):
                now = WEEK + second
                fresh = await host.reconnect()
                assert fresh and fresh.is_encrypted
                await disconnect(radio, name, fresh)
                radio.advertise(name)
            now = WEEK + 117
            assert await host.reconnect() is None
            assert observer.peak == observer.attempts == 3
            now = WEEK + 118
        print("PASS  Three reconnects per rolling minute, fourth held until expiry")
    fresh = await host.reconnect()
    assert fresh and fresh.is_encrypted
    assert len(notices) == int(name == "xbox-old-bond")
    await disconnect(radio, name, fresh)
    print("PASS ", name, "resumed encryption", "after explicit re-pair" if notices else "after seven simulated days")


async def exercise(arm, radio):
    tv = device.Device.with_hci("M60", hci.Address("C0:4C:55:4D:4F:0A"), arm, arm)
    tv.keystore = keys.MemoryKeyStore()
    screen = Display()
    tv.pairing_config_factory = lambda _: pairing.PairingConfig(
        delegate=screen, identity_address_type=pairing.PairingConfig.AddressType.RANDOM)
    await tv.power_on()
    await scan(tv, radio, NAMES)
    before = {n: address(radio, n) for n in MX}
    phone = await tv.connect(address(radio, "phone"))
    links = {n: await pair(tv, radio, n, screen) for n in PRODUCTS}
    assert len(tv.connections) == 5
    maps = {n: await exercise_input(radio, n, conn) for n, conn in links.items()}
    assert maps[XBOX[0]] != maps[XBOX[1]]
    print("PASS  Two Xbox layouts at one product ID, including triggers and Share")
    for name in MX:
        identity = links[name].peer_address
        await disconnect(radio, name, links[name])
        radio.advertise(name)
        after = address(radio, name)
        assert before[name].is_resolvable and after.is_resolvable and before[name] != after
        fresh = await tv.connect(identity)
        assert fresh.peer_address == identity and fresh.peer_resolvable_address == after
        await fresh.encrypt()
        assert fresh.is_encrypted and screen.prompts.empty()
        await disconnect(radio, name, fresh)
        print("PASS ", name, "resumed its bond after changing private address")
    for name in XBOX:
        await reconnect_pad(tv, radio, name, links[name], screen)
    await phone.disconnect()
    assert not tv.connections


def main():
    if not __debug__:
        raise RuntimeError("Run with assertions enabled")
    radio = Radio(NAMES)
    with tempfile.TemporaryDirectory() as work, ExitStack() as stack:
        card = demo.create_card(Path(work), hci_test=True)
        board = machine.Machine(stack, card, radio=radio)
        # Phone, two MX links twice each, normal controller five times and
        # four links for pair, rejection, explicit pairing and reconnect.
        asyncio.run(check(board, radio, exercise, expected_links=14))


if __name__ == "__main__":
    main()
