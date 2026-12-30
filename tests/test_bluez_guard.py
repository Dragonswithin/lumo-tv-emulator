# SPDX-License-Identifier: GPL-2.0-or-later
"""Synthetic object dictionaries only. No BlueZ runtime, adapter or bus."""
import unittest

from tools.bluez_guard import ADAPTER, ADS, DEVICE, GATT, cleanup_allowed, require_ready, snapshot


RADIO = "/org/bluez/hci0"


def add(objects, index, **overrides):
    address = f"02:00:00:00:00:{index:02X}"
    path = RADIO + "/dev_" + address.replace(":", "_")
    peer = dict(Adapter=RADIO, Address=address, AddressType="random", Alias="Synthetic",
                Connected=False, Paired=True, Bonded=True, Trusted=False, Blocked=False,
                UUIDs=["a"], ServiceData={"test": [1, 2]})
    peer.update(overrides)
    objects[path] = {DEVICE: peer}
    return path


def fixture():
    objects = {RADIO: {
        ADAPTER: dict(Powered=True, Discovering=False, Pairable=False,
                      Discoverable=False, Roles=["central", "peripheral"]),
        ADS: dict(ActiveInstances=0, SupportedInstances=3),
        GATT: {},
    }}
    for i in range(9):
        add(objects, i, Trusted=True)
    add(objects, 12, Paired=False, Bonded=False)
    return objects


class GuardTest(unittest.TestCase):
    def test_all_devices_including_inactive_and_unpaired(self):
        state = snapshot(fixture())
        require_ready(state)
        self.assertEqual(len(state.paired), 9)
        self.assertEqual(len(state.devices), 10)
        self.assertFalse(state.connected)
        self.assertEqual(state.active, 0)
        for text in (repr(state), repr(state.settings)):
            self.assertNotIn("Synthetic", text)
            self.assertNotIn("dev_", text)
            self.assertNotIn("02:00:", text)

    def test_ambiguous_or_incomplete(self):
        for count in (0, 2):
            with self.assertRaises(ValueError):
                snapshot({f"/adapter{i}": {ADAPTER: {}} for i in range(count)})
        for key in ("Adapter", "Connected", "Paired"):
            objects = fixture()
            del objects[add(objects, 10)][DEVICE][key]
            with self.assertRaises(ValueError):
                snapshot(objects)

    def test_preflight(self):
        for iface, key, value in [
            (ADAPTER, "Powered", False), (ADAPTER, "Discovering", True),
            (ADAPTER, "PowerState", "off-enabling"), (ADAPTER, "Roles", ["central"]),
            (ADS, "ActiveInstances", 1), (ADS, "SupportedInstances", 0),
            (ADS, "ActiveInstances", None), (ADAPTER, "Discovering", None),
        ]:
            objects = fixture()
            objects[RADIO][iface][key] = value
            with self.assertRaises(ValueError):
                require_ready(snapshot(objects))
        for interface in (GATT, ADS):
            objects = fixture()
            del objects[RADIO][interface]
            with self.assertRaises(ValueError):
                require_ready(snapshot(objects))
        objects = fixture()
        add(objects, 1, Connected=True, Paired=False)
        with self.assertRaises(ValueError):
            require_ready(snapshot(objects))

    def test_both_connected_and_disconnected_confirmed_new_peer(self):
        for connected in (True, False):
            objects = fixture()
            before = snapshot(objects)
            path = add(objects, 10, Connected=connected)
            after = snapshot(objects)
            self.assertTrue(cleanup_allowed(before, after, path))
            self.assertFalse(cleanup_allowed(before, after, None))
            self.assertFalse(cleanup_allowed(before, after, next(iter(before.paired))))
            self.assertFalse(cleanup_allowed(before, before, path))

    def test_same_adapter_and_new_identity_required(self):
        objects = fixture()
        before = snapshot(objects)
        path = add(objects, 10)
        objects[path][DEVICE]["Adapter"] = "/org/bluez/hci1"
        with self.assertRaises(ValueError):
            snapshot(objects)
        add(objects, 10, Address="02:00:00:00:00:0c")
        self.assertFalse(cleanup_allowed(before, snapshot(objects), path))

    def test_preexisting_peer_newly_paired_does_not_qualify(self):
        objects = fixture()
        before = snapshot(objects)
        path = add(objects, 12)
        self.assertFalse(cleanup_allowed(before, snapshot(objects), path))

    def test_refuse_missing_or_unsafe_peer_state(self):
        for key, value in [("Paired", False), ("Bonded", False), ("Trusted", True),
                           ("Blocked", True), ("Address", None), ("Trusted", None), ("Bonded", None)]:
            objects = fixture()
            before = snapshot(objects)
            path = add(objects, 10)
            if value is None:
                del objects[path][DEVICE][key]
            else:
                objects[path][DEVICE][key] = value
            self.assertFalse(cleanup_allowed(before, snapshot(objects), path))

    def test_record_disturbed_even_beyond_sixth_bond(self):
        objects = fixture()
        before = snapshot(objects)
        old = add(objects, 8, Trusted=True)
        self.assertEqual(before.settings, snapshot(objects).settings)
        objects[old][DEVICE]["ServiceData"]["test"].append(3)
        self.assertNotEqual(before.settings, snapshot(objects).settings)
        path = add(objects, 10)
        self.assertFalse(cleanup_allowed(before, snapshot(objects), path))

    def test_unrelated_change_blocks_cleanup(self):
        for kind in ("ad", "config", "extra", "lost", "connected", "renamed"):
            objects = fixture()
            before = snapshot(objects)
            path = add(objects, 10)
            if kind == "ad":
                objects[RADIO][ADS]["ActiveInstances"] = 1
            elif kind == "config":
                objects[RADIO][ADAPTER]["Pairable"] = True
            elif kind == "extra":
                add(objects, 11, Paired=False, Bonded=False)
            elif kind == "lost":
                del objects[next(iter(before.paired))]
            elif kind == "connected":
                add(objects, 12, Paired=False, Bonded=False, Connected=True)
            else:
                add(objects, 12, Paired=False, Bonded=False, Alias="Changed")
            self.assertFalse(cleanup_allowed(before, snapshot(objects), path))


if __name__ == "__main__":
    unittest.main()
