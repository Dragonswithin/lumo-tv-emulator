# SPDX-License-Identifier: GPL-2.0-or-later
"""D-Bus marshalling and consent checks, without connecting to any bus."""
import importlib.util
from pathlib import Path
import sys
import unittest
from unittest.mock import MagicMock, patch

if importlib.util.find_spec('dbus') and importlib.util.find_spec('gi'):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
    try:
        import bluez_test as lab
    finally:
        sys.path.pop(0)
else:
    lab = None


@unittest.skipIf(lab is None, 'needs dbus-python and gi')
class PeripheralTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.object(lab.dbus.service.Object, '__init__', return_value=None))
        self.bus = MagicMock()
        self.bus.get_name_owner.return_value = ':1.4'
        self.before = MagicMock(adapter='/org/bluez/hci0', devices={}, paired=frozenset())

    def app(self, name, dry=False):
        return lab.Application(self.bus, MagicMock(), self.before, name, dry, 90)

    def test_dry_never_sends(self):
        for role in lab.KINDS:
            with self.subTest(role=role):
                app = self.app(role, True)
                objects = app.GetManagedObjects(app.owner)
                msg = lab.dbus.lowlevel.MethodCallMessage(lab.BLUEZ, '/', lab.SERVER, 'Example')
                msg.append(objects, signature='a{oa{sa{sv}}}')
                msg.append(app.ad.props, signature='a{sv}')
                self.assertEqual(app.ad.props['Timeout'], 5)
                self.assertEqual(app.ad.props['Type'], 'broadcast')
                for c in [app.battery, *app.reports.values()]:
                    with self.assertRaises(lab.Denied):
                        c.StartNotify(app.owner)
                    with self.assertRaises(lab.Denied):
                        c.ReadValue({}, app.owner)
                self.assertFalse(app.guard.send.called)

    def test_report_references(self):
        app = self.app('reordered')
        refs = [n.value for n in app.nodes if isinstance(n, lab.Reference)]
        self.assertEqual(refs, [bytes([2, 1]), bytes([1, 1])])
        self.assertEqual({i for i, _ in app.layout.events}, {1})
        self.assertEqual(self.app('no-code').layout.events, ())
        self.assertFalse(self.app('heart-rate').reports)
        self.assertFalse(self.app('speaker').reports)
        self.assertNotIn('LocalName', self.app('no-name').ad.props)

    def test_only_authenticated_keyboard(self):
        app = self.app('keyboard')
        self.assertIn('encrypt-authenticated-read', app.reports[1].props['Flags'])
        app.began = 1
        with self.assertRaises(lab.Denied):
            app.reports[1].ReadValue({'device': '/invalid'}, ':1.90')
        with self.assertRaises(lab.Denied):
            app.reports[1].ReadValue({}, app.owner)
        self.assertFalse(app.guard.send.called)

    def test_subscribe_alone_is_not_a_peer(self):
        app = self.app('mouse')
        app.reports[1].StartNotify(app.owner)
        peer = '/org/bluez/hci0/dev_example'
        current = MagicMock(connected={peer}, paired={peer},
                            devices={peer: dict(Paired=True, Bonded=True)})
        with patch.object(lab, 'state', return_value=current), patch.object(lab.GLib, 'idle_add'):
            app.advance()
            self.assertEqual(app.sent, 0)
            app.began = 1
            app.reports[1].ReadValue({'device': peer}, app.owner)
            self.assertTrue(app.claimed)
            app.guard.send.assert_called_once_with(peer.encode())
            current.connected = {peer, '/second'}
            with patch.object(lab, 'log'):
                self.assertFalse(app.advance())
            self.assertEqual(app.sent, 0)
