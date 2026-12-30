# SPDX-License-Identifier: GPL-2.0-or-later
"""Opt-in, memory-only LE fixtures. The only transport is Bumble's LocalLink.

Use Lumo TV's locked sources/phone and home on PYTHONPATH. The three
accessories understood by home/src/accessories.rs come from its hid_lab
directly. All report IDs live in the Report Reference descriptors.
"""

import asyncio
from collections import deque
from contextlib import AsyncExitStack
from dataclasses import replace
import struct
import time

import hid_lab
from bumble import att, controller, core, device, gatt, hci, keys, link, pairing

from . import le_gamepad, le_privacy


DEFAULT = ("keyboard", "mouse", "gamepad", "remote")
NAMES = (*DEFAULT, "broken", "phone")
APPEARANCE = (0x03C1, 0x03C2, 0x03C4, 0x0180, 0x03C1)
# USB-IF PnP IDs reported for the Bluetooth transports. The two Xbox
# fixtures simulate different firmware layouts at the same product ID.
MODELS = {
    "mx-keyboard": ("MX Mechanical", 0x046d, 0xb366, 0x03c1),
    "mx-mouse": ("MX Master 3S", 0x046d, 0xb034, 0x03c2),
    "xbox": ("Xbox Wireless Controller", 0x045e, 0x0b13, 0x03c4),
    "xbox-old-bond": ("Xbox Wireless Controller", 0x045e, 0x0b13, 0x03c4),
}
MX = ("mx-keyboard", "mx-mouse")
XBOX = ("xbox", "xbox-old-bond")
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
    label = f"Lab {name}".encode("ascii")
    if name in MODELS:
        title, vendor, product, _ = MODELS[name]
        label = title.encode("ascii")
        # USB-IF vendor ID source, unknown product version. No serial number.
        dev.add_service(gatt.Service(gatt.GATT_DEVICE_INFORMATION_SERVICE, [
            gatt.Characteristic(gatt.GATT_PNP_ID_CHARACTERISTIC, PROP.READ, PERM.READABLE,
                                struct.pack("<BHHH", 2, vendor, product, 0)),
            gatt.Characteristic(gatt.GATT_MANUFACTURER_NAME_STRING_CHARACTERISTIC, PROP.READ, PERM.READABLE,
                                b"Logitech" if name in MX else b"Microsoft"),
        ]))
    _protect_values(server)
    gap = server.get_service_attribute(gatt.GATT_GENERIC_ACCESS_SERVICE)
    gap.device_name_characteristic.value = label
    gap.appearance_characteristic.value = struct.pack("<H", appearance)
    # Flags, complete list of service UUIDs, appearance, complete local name.
    prefix = bytes.fromhex("02 01 06 05 03 12 18 0f 18 03 19") + struct.pack("<H", appearance)
    short = label[:31 - len(prefix) - 2]
    dev.advertising_data = prefix + bytes([len(short) + 1, 9 if short == label else 8]) + short
    dev.scan_response_data = (bytes([len(label) + 1, 9]) + label) if short != label else b""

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
        self.attempts = {}
        self.peaks = {}
        self.rejected_variant_armed = True

    @classmethod
    async def create(cls, air: link.LocalLink, stack: AsyncExitStack, *, secure: bool = True, models=()):
        if not isinstance(air, link.LocalLink) or type(secure) is not bool:
            raise ValueError("Expected LocalLink and a boolean Secure Connections setting")
        lab = cls(secure)
        fixtures = dict(FIXTURES)
        for name in MODELS:
            if name in models:
                fixtures[name] = (hid_lab.FIXTURES[MX.index(name)] if name in MX else
                                  le_gamepad.fixture(variant=name == "xbox-old-bond"))
        for name, fixture in fixtures.items():
            # Keep stable identities when other peripherals aren't requested.
            i = (*FIXTURES, *MODELS).index(name)
            # hid_lab uses public address suffix i + 11. The phone owns 0x10.
            index = i + 1 if name in MODELS else i
            accessory = await hid_lab.Accessory.create(air, stack, index, fixture)
            battery = gatt.Characteristic(gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC, PROP.READ | PROP.NOTIFY,
                                          PERM.READABLE | PERM.READ_REQUIRES_ENCRYPTION, bytes([90 - i * 5]))
            appearance = MODELS[name][3] if name in MODELS else APPEARANCE[i]
            _setup(accessory, name, appearance, secure, battery)
            if name in MX:
                await le_privacy.configure(accessory.peripheral, name, secure)
            if name in MODELS:
                lab.attempts[name] = deque()
                lab.peaks[name] = 0
                accessory.peripheral.on("connection", lambda _, n=name: lab._connected(n))
            lab.devices[name] = accessory.peripheral
            lab.hid[name] = accessory
            lab.batteries[name] = battery
        lab.devices["phone"] = await _phone(air, stack)
        stack.push_async_callback(lab.close)
        return lab

    def _connected(self, name):
        now = time.monotonic()
        recent = self.attempts[name]
        while recent and recent[0] <= now - 60:
            recent.popleft()
        recent.append(now)
        self.peaks[name] = max(self.peaks[name], len(recent))

    def status(self, name: str):
        dev = self.devices[name]
        connection = next(iter(dev.connections.values()), None)
        hid = self.hid.get(name)
        subscribed = bool(connection and hid and dev.gatt_server.read_cccd(connection, hid.report)[0] & 1)
        return dict(name=name, address=str(dev.random_address), advertising=dev.is_advertising,
                    connected=bool(connection), encrypted=bool(connection and connection.encryption),
                    subscribed=subscribed, held=bool(hid and hid.report.value != hid.fixture.neutral),
                    bonded=bool(dev.keystore.all_keys), battery=self.batteries[name].value[0] if hid else None,
                    waiting_for_passkey=name == "mx-keyboard" and le_privacy.waiting(dev),
                    peak_links_per_minute=self.peaks.get(name, 0),
                    secure=self.secure if hid else None)

    async def advertise(self, name: str) -> None:
        dev = self.devices[name]
        if not dev.connections and not dev.is_advertising:
            if name in MX:
                await le_privacy.rotate(dev)
            if name == "xbox-old-bond" and self.rejected_variant_armed and dev.keystore.all_keys:
                # One simulated loss on the controller side only. The next
                # explicit pairing must be able to establish a lasting bond.
                await dev.keystore.delete_all()
                self.rejected_variant_armed = False
            response = dev.scan_response_data if name in MODELS else b""
            await dev.start_advertising(scan_response_data=response, advertising_interval_min=100,
                                        advertising_interval_max=100)

    async def enter_passkey(self, name, digits):
        if name != "mx-keyboard":
            raise ValueError("Expected the MX keyboard")
        await le_privacy.enter_passkey(self.devices[name], digits)

    async def xbox_input(self, name, **fields):
        if name not in XBOX:
            raise ValueError("Expected an Xbox controller")
        value = le_gamepad.encode(variant=name == "xbox-old-bond", **fields)
        await self._notify(name, value)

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
        if name not in self.hid:
            raise ValueError("Expected an input accessory")
        fixture = self.hid[name].fixture
        await self._notify(name, fixture.held if held else fixture.neutral)

    async def _notify(self, name, value):
        state = self.status(name)
        if not (state["encrypted"] and state["subscribed"]):
            raise ValueError(f"{name} needs an encrypted HID subscription")
        hid = self.hid[name]
        hid.report.value = value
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
