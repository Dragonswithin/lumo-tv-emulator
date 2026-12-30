# SPDX-License-Identifier: GPL-2.0-or-later
"""In-memory comparisons only. Never open a bus, log a device or change a bond."""
from collections.abc import Mapping
from dataclasses import dataclass

ADAPTER = "org.bluez.Adapter1"
GATT = "org.bluez.GattManager1"
ADS = "org.bluez.LEAdvertisingManager1"
DEVICE = "org.bluez.Device1"


def _plain(value):
    """Detach nested values, including dbus-python scalars and unpacked variants."""
    if isinstance(value, Mapping):
        return {_plain(k): _plain(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [_plain(item) for item in value]
    if isinstance(value, str):
        return str(value)
    if isinstance(value, (bytes, bytearray)):
        return bytes(value)
    if isinstance(value, bool) or type(value).__name__ == "Boolean":
        return bool(value)
    if isinstance(value, int):
        return int(value)
    if hasattr(value, "unpack"):
        return _plain(value.unpack())
    if hasattr(value, "signature") and hasattr(value, "value"):
        return _plain(value.value)
    return value


@dataclass(frozen=True, repr=False)
class _Settings:
    adapter: str
    radio: dict
    paired: dict

    def __repr__(self):
        return "<adapter and pairing settings>"


@dataclass(frozen=True, repr=False)
class Snapshot:
    adapter: str
    paired: frozenset
    devices: dict
    connected: frozenset
    active: int
    settings: _Settings

    def __repr__(self):
        return (f"Snapshot(paired={len(self.paired)}, connected={len(self.connected)}, "
                f"active={self.active})")


def snapshot(objects):
    """Take a private copy of the sole adapter and every known Device1."""
    radios = [path for path, interfaces in objects.items() if ADAPTER in interfaces]
    if len(radios) != 1:
        raise ValueError("Expected exactly one Bluetooth adapter")
    adapter = str(radios[0])
    radio = _plain(objects[radios[0]])
    props = radio.get(ADS, {})
    active = props.get("ActiveInstances", -1) if isinstance(props, dict) else -1
    if type(active) is not int:
        active = -1
    devices = {}
    connected, paired = set(), {}
    for path, interfaces in objects.items():
        if DEVICE not in interfaces:
            continue
        path = str(path)
        dev = _plain(interfaces[DEVICE])
        if not isinstance(dev, dict) or not all(
                type(dev.get(k)) is bool for k in ("Paired", "Connected")):
            raise ValueError("Incomplete device state")
        if (dev.get("Adapter") != adapter or not path.startswith(adapter + "/dev_")
                or "/" in path[len(adapter) + 1:]):
            raise ValueError("Ambiguous device adapter")
        devices[path] = dev
        if dev["Paired"]:
            paired[path] = _plain(interfaces)
        if dev["Connected"]:
            connected.add(path)
    return Snapshot(adapter, frozenset(paired), devices, frozenset(connected),
                    active, _Settings(adapter, radio, paired))


def require_ready(state):
    """No changes to adapter settings, existing connections or advertisements."""
    radio = state.settings.radio
    adapter = radio[ADAPTER]
    if (not isinstance(adapter, dict) or adapter.get("Powered") is not True
            or adapter.get("PowerState", "on") != "on"):
        raise ValueError("Bluetooth adapter is not powered on")
    if state.connected:
        raise ValueError("An existing device is connected")
    if adapter.get("Discovering") is not False:
        raise ValueError("Discovery is active or unknown")
    if not isinstance(radio.get(GATT), dict) or not isinstance(radio.get(ADS), dict):
        raise ValueError("Missing GATT or advertising manager")
    instances = radio[ADS].get("SupportedInstances")
    if type(instances) is not int or instances <= 0 or type(state.active) is not int or state.active != 0:
        raise ValueError("Advertising busy or unavailable")
    roles = adapter.get("Roles")
    if roles is not None and (not isinstance(roles, list) or not any(
            role in ("peripheral", "central-peripheral") for role in roles)):
        raise ValueError("No peripheral role")


def cleanup_allowed(before, after, path):
    """The caller must supply the authenticated encrypted read's exact device.

    Check again after unregistering. Never infer a peer from a connection,
    subscription, name, count or address. A simultaneous change vetoes removal.
    """
    try:
        require_ready(before)
    except ValueError:
        return False
    if (not isinstance(path, str) or before.adapter != after.adapter
            or before.settings.radio != after.settings.radio
            or path in before.devices or path not in after.devices
            or after.devices.keys() != before.devices.keys() | {path}
            or after.paired != before.paired | {path}
            or after.connected - {path}):
        return False
    if any(after.devices[p] != d for p, d in before.devices.items()):
        return False
    if any(after.settings.paired[p] != old for p, old in before.settings.paired.items()):
        return False
    peer = after.devices[path]
    if (peer.get("Adapter") != before.adapter or peer.get("Paired") is not True
            or peer.get("Bonded") is not True or peer.get("Trusted") is not False
            or peer.get("Blocked", False) is not False):
        return False
    # A rediscovered identity under another object path is not a new peer.
    address = peer.get("Address")
    if not isinstance(address, str) or not address:
        return False
    for old in before.devices.values():
        previous = old.get("Address")
        if not isinstance(previous, str) or not previous or previous.casefold() == address.casefold():
            return False
    return True
