# SPDX-License-Identifier: GPL-2.0-or-later
"""Opt-in, memory-only LE fixtures. The only transport is Bumble's LocalLink.

Use Lumo TV's locked sources/phone and home on PYTHONPATH. The three
accessories understood by home/src/accessories.rs come from its hid_lab
directly. All report IDs live in the Report Reference descriptors.
"""

import asyncio
from contextlib import AsyncExitStack
from dataclasses import replace
import struct

import hid_lab
from bumble import att, controller, core, device, gatt, hci, keys, link, pairing


DEFAULT = ("keyboard", "mouse", "gamepad", "remote")
NAMES = (*DEFAULT, "broken", "phone")
APPEARANCE = (0x03C1, 0x03C2, 0x03C4, 0x0180, 0x03C1)
REMOTE = hid_lab.Fixture(
    "Consumer remote", bytes.fromhex(
        "05 0c 09 01 a1 01 85 01 15 00 26 ff 03 19 00 2a ff 03 75 10 95 01 81 00 c0"),
    bytes(2), b"\xcd\0", "play/pause")
# A keyboard-length report with a map that ends halfway through the Report ID item.
BROKEN = hid_lab.Fixture("Broken map", hid_lab.FIXTURES[0].report_map[:7], bytes(8),
                         hid_lab.FIXTURES[0].held, "invalid")
FIXTURES = dict(zip(NAMES[:-1], (*hid_lab.FIXTURES, REMOTE, BROKEN), strict=True))
CCCD = gatt.GATT_CLIENT_CHARACTERISTIC_CONFIGURATION_DESCRIPTOR
PERM = att.Attribute.Permissions
PROP = gatt.Characteristic.Properties

# BT_PHONE_PRIMARY in lumo-bluetooth.h, handles and UUIDs in lumo-peer.h.
# Only the metadata of the six-attribute fixture belongs to the phone.
PHONE_ADDRESS = "C2:57:07:21:00:02"
PHONE_AD = bytes.fromhex("02 01 06 07 ff 58 00 c1 11 46 00")
PHONE_SERVICE = core.UUID("69A3DBA5-CBC1-4B5D-91F6-F8109BED2EA8")


class _NoPairing(pairing.PairingDelegate):
    async def accept(self):
        return False


def _no_read(_connection):
    raise att.ATT_Error(att.ATT_READ_NOT_PERMITTED_ERROR)


def _no_write(_connection, _value):
    raise att.ATT_Error(att.ATT_WRITE_NOT_PERMITTED_ERROR)


def _protect_values(server):
    # Bumble checks authorization flags on writes even for a raw handle,
    # whereas READABLE by itself allows a write to replace a static value.
    for attr in server.attributes:
        if attr.permissions & PERM.READABLE and not attr.permissions & PERM.WRITEABLE:
            attr.permissions |= PERM.WRITE_REQUIRES_AUTHORIZATION


async def _phone(air, stack):
    # The stock six-handle discovery layout starts at 1, with no GAP or
    # GATT service ahead of it. No application value or CCCD has storage.
    radio = controller.Controller("Phone", link=air, public_address="02:4C:55:4D:4F:10")
    stack.callback(air.remove_controller, radio)
    config = device.DeviceConfiguration(name="Phone", address=hci.Address(PHONE_ADDRESS),
                                        gap_service_enabled=False, gatt_service_enabled=False)
    phone = device.Device.from_config_with_hci(config, radio, radio)
    phone.keystore = keys.MemoryKeyStore()
    phone.pairing_config_factory = lambda _: pairing.PairingConfig(bonding=False, delegate=_NoPairing())
    phone.gatt_server.max_mtu = 23
    denied = att.AttributeValue(_no_read, _no_write)
    descriptor = gatt.Descriptor(CCCD, PERM(0), denied)
    phone.add_service(gatt.Service(PHONE_SERVICE, [
        gatt.Characteristic("9D592C00-2710-63B3-92AC-E1072B9843D2", PROP.READ | PROP.WRITE | PROP.NOTIFY,
                            PERM(0), denied, descriptors=[descriptor]),
        gatt.Characteristic("9D592CFF-2710-63B3-92AC-E1072B9843D2", PROP.WRITE | PROP.WRITE_WITHOUT_RESPONSE,
                            PERM(0), denied),
    ]))
    _protect_values(phone.gatt_server)
    phone.advertising_data = PHONE_AD
    await phone.power_on()
    stack.push_async_callback(phone.power_off)
    return phone


class _AccessoryBonds(keys.MemoryKeyStore):
    """Translate Bumble 0.0.236's legacy responder slots to the reconnect roles."""

    async def update(self, name, bond):
        # These fixtures always pair as the peripheral. SMP stores the
        # responder's distributed key in ltk_central on both sides. The
        # peripheral's reconnect lookup expects it in ltk_peripheral.
        # Secure Connections has a single shared slot and needs no change.
        if bond.ltk is None and bond.ltk_central is not None:
            bond = replace(bond, ltk_peripheral=bond.ltk_central, ltk_central=bond.ltk_peripheral)
        await super().update(name, bond)


def _setup(accessory, name, appearance, secure, battery):
    dev = accessory.peripheral
    dev.keystore = _AccessoryBonds()
    dev.pairing_config_factory = lambda _: pairing.PairingConfig(
        sc=secure, mitm=False, identity_address_type=pairing.PairingConfig.AddressType.RANDOM)
    dev.add_service(gatt.Service(gatt.GATT_BATTERY_SERVICE, [battery]))
    server = dev.gatt_server
    for service, characteristic in ((gatt.GATT_BATTERY_SERVICE, battery),
                                    (gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE, accessory.report)):
        cccd = server.get_descriptor_attribute(service, characteristic.uuid, CCCD)
        cccd.permissions |= PERM.READ_REQUIRES_ENCRYPTION | PERM.WRITE_REQUIRES_ENCRYPTION
    _protect_values(server)
    label = f"Lab {name}".encode("ascii")
    gap = server.get_service_attribute(gatt.GATT_GENERIC_ACCESS_SERVICE)
    gap.device_name_characteristic.value = label
    gap.appearance_characteristic.value = struct.pack("<H", appearance)
    # Flags, complete list of service UUIDs, appearance, complete local name.
    dev.advertising_data = (bytes.fromhex("02 01 06 05 03 12 18 0f 18 03 19") +
                            struct.pack("<HBB", appearance, len(label) + 1, 9) + label)

    def connected(connection):
        def disconnected(_reason):
            # Forget a held key even if the central dropped us. Never put
            # a synthetic key-up on the wire when a link disappears.
            accessory.report.value = accessory.fixture.neutral

        connection.once("disconnection", disconnected)

    dev.on("connection", connected)


class Accessories:
    """A set of fixed peripherals and one discovery phone on the guest's virtual air."""

    def __init__(self, secure):
        self.secure = secure
        self.devices = {}
        self.hid = {}
        self.batteries = {}

    @classmethod
    async def create(cls, air: link.LocalLink, stack: AsyncExitStack, *, secure: bool = True):
        if not isinstance(air, link.LocalLink) or type(secure) is not bool:
            raise ValueError("Expected LocalLink and a boolean Secure Connections setting")
        lab = cls(secure)
        for i, (name, fixture) in enumerate(FIXTURES.items()):
            accessory = await hid_lab.Accessory.create(air, stack, i, fixture)
            battery = gatt.Characteristic(gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC, PROP.READ | PROP.NOTIFY,
                                          PERM.READABLE | PERM.READ_REQUIRES_ENCRYPTION, bytes([90 - i * 5]))
            _setup(accessory, name, APPEARANCE[i], secure, battery)
            lab.devices[name] = accessory.peripheral
            lab.hid[name] = accessory
            lab.batteries[name] = battery
        lab.devices["phone"] = await _phone(air, stack)
        stack.push_async_callback(lab.close)
        return lab

    def status(self, name: str):
        dev = self.devices[name]
        connection = next(iter(dev.connections.values()), None)
        hid = self.hid.get(name)
        subscribed = bool(connection and hid and dev.gatt_server.read_cccd(connection, hid.report)[0] & 1)
        return dict(name=name, address=str(dev.random_address), advertising=dev.is_advertising,
                    connected=bool(connection), encrypted=bool(connection and connection.encryption),
                    subscribed=subscribed, held=bool(hid and hid.report.value == hid.fixture.held),
                    bonded=bool(dev.keystore.all_keys), battery=self.batteries[name].value[0] if hid else None,
                    secure=self.secure if hid else None)

    async def advertise(self, name: str) -> None:
        dev = self.devices[name]
        if not dev.connections and not dev.is_advertising:
            await dev.start_advertising(scan_response_data=b"", advertising_interval_min=100,
                                        advertising_interval_max=100)

    async def withdraw(self, name: str, *, lost: bool = False) -> None:
        """Sleep or model an expired supervision timer. Keep bonds for the next advertisement."""
        dev = self.devices[name]
        await dev.stop_advertising()
        reason = (hci.HCI_CONNECTION_TIMEOUT_ERROR if lost else
                  hci.HCI_REMOTE_DEVICE_TERMINATED_CONNECTION_DUE_TO_POWER_OFF_ERROR)
        for connection in list(dev.connections.values()):
            await connection.disconnect(reason)
            # LocalLink schedules the peer's HCI completion one event-loop
            # turn later. Deliver that before freeing or reusing the link.
            await asyncio.sleep(0)

    async def close(self):
        for name in self.devices:
            await self.withdraw(name)

    async def _send(self, name, held):
        state = self.status(name)
        if not (state["encrypted"] and state["subscribed"]):
            raise ValueError(f"{name} needs an encrypted HID subscription")
        hid = self.hid[name]
        hid.report.value = hid.fixture.held if held else hid.fixture.neutral
        await hid.peripheral.notify_subscribers(hid.report)

    async def press(self, name: str) -> None:
        await self._send(name, True)

    async def release(self, name: str) -> None:
        await self._send(name, False)

    async def set_battery(self, name: str, level: int) -> None:
        if name not in self.batteries or type(level) is not int or not 0 <= level <= 100:
            raise ValueError("Expected an accessory and a whole battery percentage")
        battery = self.batteries[name]
        battery.value = bytes([level])
        if self.status(name)["encrypted"]:
            await self.devices[name].notify_subscribers(battery)
