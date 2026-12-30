# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise a full, fake BlueZ visit with a manual monotonic clock."""
import unittest
from unittest.mock import MagicMock, patch

if __package__:
    from .test_bluez_guard import add, fixture
    from .test_bluez_test import lab
else:
    from test_bluez_guard import add, fixture
    from test_bluez_test import lab


@unittest.skipIf(lab is None, 'needs dbus-python and gi')
class SleepTests(unittest.TestCase):
    def setUp(self):
        self.now = 10.0
        self.lines = []
        self.enterContext(patch.object(lab, 'log', self.lines.append))
        self.enterContext(patch.object(lab.time, 'monotonic', lambda: self.now))
        self.enterContext(patch.object(lab.dbus.service.Object, '__init__', return_value=None))
        self.enterContext(patch.object(lab.dbus, 'Interface', lambda obj, iface: obj))
        self.enterContext(patch.object(lab.GLib, 'timeout_add'))
        self.enterContext(patch.object(lab.GLib, 'timeout_add_seconds'))
        self.enterContext(patch.object(lab.GLib, 'idle_add', lambda fn: fn()))
        self.signal_add = self.enterContext(patch.object(lab.GLibUnix, 'signal_add'))
        self.objects = fixture()
        self.before = lab.snapshot(self.objects)
        self.bus, self.device, self.radio = MagicMock(), MagicMock(), MagicMock()
        self.bus.get_name_owner.return_value = ':1.12'

        def get_object(owner, path, introspect):
            if path in ('/', self.before.adapter):
                return self.radio
            self.assertEqual((owner, path), (':1.12', self.peer))
            return self.device

        self.bus.get_object.side_effect = get_object
        self.enterContext(patch.object(lab, 'state', lambda bus: lab.snapshot(self.objects)))
        self.app = lab.Application(self.bus, MagicMock(), self.before, 'sleep', False, 240)
        self.app.agent, self.app.loop = MagicMock(), MagicMock()
        self.pointer = self.app.reports[1]
        self.pointer.PropertiesChanged = MagicMock()
        self.radio.RegisterApplication.side_effect = lambda *a, **kw: kw['reply_handler']()
        self.radio.RegisterAdvertisement.side_effect = lambda *a, **kw: kw['reply_handler']()
        self.peer = None

    def advance(self, seconds=.06):
        self.now += seconds
        self.app.advance(lab.snapshot(self.objects), self.now)

    def connected(self, yes):
        self.objects[self.peer][lab.DEVICE]['Connected'] = yes
        self.app.changed(lab.DEVICE, dict(Connected=yes), [], self.peer)

    def notify(self):
        self.pointer.StartNotify(self.app.owner)

    def pair(self):
        self.peer = add(self.objects, 18, Connected=True)
        self.pointer.ReadValue(dict(device=self.peer), self.app.owner)
        self.notify()
        self.now += 1

    def burst(self):
        sent = self.app.sent
        for _ in range(20):
            self.advance()
        self.assertEqual(self.app.sent, sent + 20)
        self.advance(1.1)

    def quiet(self, seconds):
        self.connected(False)
        self.assertFalse(self.pointer.subscribed)
        self.assertFalse(self.app.on_air)
        self.advance(seconds - .1)
        self.assertFalse(self.app.on_air)
        self.advance(.11)
        self.assertTrue(self.app.on_air)

    def return_peer(self):
        self.now += .2
        self.connected(True)
        self.advance(.1)
        self.assertFalse(self.app.on_air)
        self.notify()

    def visit(self, scenario, reason, can_remove=True):
        def events():
            self.pair()
            scenario()

        self.app.loop.run.side_effect = events
        status = self.app.run()
        self.assertEqual(self.app.reason, reason)
        self.assertEqual(status, int(reason not in ('complete', 'signal')))
        self.assertFalse(self.app.on_air)
        self.app.guard.send.assert_called_once_with(self.peer.encode())
        self.radio.UnregisterApplication.assert_called_once()
        self.assertEqual(self.radio.RegisterAdvertisement.call_count,
                         self.radio.UnregisterAdvertisement.call_count)
        self.assertEqual(lab.cleanup_allowed(self.before, lab.snapshot(self.objects), self.peer),
                         can_remove)
        self.assertNotIn(self.peer, str(self.lines))
        self.assertNotIn(self.objects[self.peer][lab.DEVICE]['Address'], str(self.lines))
        self.assertEqual(self.pointer.PropertiesChanged.call_count, self.app.sent)

    def test_returns_three_times(self):
        def events():
            self.burst()
            for i, seconds in enumerate((5, 5, 45), 1):
                self.assertEqual(self.device.Disconnect.call_count, i)
                self.quiet(seconds)
                self.return_peer()
                self.assertEqual(self.app.sent, i * 20)
                self.burst()
            self.advance(29.9)
            self.assertIsNone(self.app.reason)
            self.advance(.2)

        self.visit(events, 'complete')
        self.assertEqual(self.app.sent, 80)
        self.assertEqual([line for line in self.lines if line.startswith('round=')], [
            f'round={i} source=mouse silence_s={s} connected_ms=200.0 '
            'subscribed_ms=300.0 first_ms=360.0 sent=20 result=ok'
            for i, s in enumerate((5, 5, 45), 1)])

    def test_tv_standby_and_stale_reply(self):
        def events():
            previous = lab.snapshot(self.objects)
            requested = self.now
            self.now += .1
            self.connected(False)
            self.app.advance(previous, requested)
            self.device.Disconnect.assert_not_called()
            self.advance(5.1)
            self.return_peer()
            self.burst()
            for seconds in (5, 5, 45):
                self.quiet(seconds)
                self.return_peer()
                self.burst()
            self.advance(31)

        self.visit(events, 'complete')
        self.assertEqual(self.device.Disconnect.call_count, 3)
        self.assertTrue(any('round=1 source=tv silence_s=5' in s for s in self.lines))

    def test_standby_after_last_scheduled_round(self):
        def events():
            self.burst()
            for seconds in (5, 5, 45):
                self.quiet(seconds)
                self.return_peer()
                self.burst()
            self.advance(15)
            self.assertEqual(self.app.sent, 80)
            self.assertTrue(any('round=3 ' in s and 'result=ok' in s for s in self.lines))
            self.quiet(5)
            self.return_peer()
            self.burst()

        self.visit(events, 'complete')
        self.assertEqual(self.app.sent, 100)
        self.assertEqual(self.device.Disconnect.call_count, 3)
        self.assertTrue(any('round=4 source=tv silence_s=5' in s and 'first_ms=360.0' in s
                            for s in self.lines))

    def test_tv_returns_late(self):
        def events():
            self.burst()
            self.quiet(5)
            self.now += 20.01
            self.connected(True)
            self.advance()
        self.visit(events, 'return-timeout')
        self.assertEqual(self.app.sent, 20)
        self.assertTrue(any('round=1 ' in s and 'result=return-timeout' in s for s in self.lines))

    def test_missing_new_subscription(self):
        def events():
            self.burst()
            self.quiet(5)
            self.connected(True)
            self.advance(19)
            self.advance(1.1)

        self.visit(events, 'return-timeout')
        self.assertEqual(self.app.sent, 20)

    def test_stranger_instead_of_tv(self):
        def events():
            self.burst()
            self.quiet(5)
            foreign = add(self.objects, 19, Connected=True)
            self.app.changed(lab.DEVICE, dict(Connected=True), [], foreign)

        self.visit(events, 'foreign', False)
        self.device.Disconnect.assert_called_once()

    def test_bond_lost_during_silence(self):
        def events():
            self.burst()
            self.connected(False)
            self.objects[self.peer][lab.DEVICE]['Bonded'] = False
            self.advance(2)

        self.visit(events, 'bond-lost', False)
        self.radio.RegisterAdvertisement.assert_called_once()

    def test_signal_during_silence(self):
        def events():
            self.burst()
            self.connected(False)
            self.signal_add.call_args_list[1].args[2]()
            self.advance(6)

        self.visit(events, 'signal')
        self.radio.RegisterAdvertisement.assert_called_once()

    def test_existing_device_changed(self):
        def events():
            self.objects[next(iter(self.before.paired))][lab.DEVICE]['Alias'] = 'changed'
            self.advance()

        self.visit(events, 'state-changed', False)
        self.device.Disconnect.assert_not_called()

    def test_no_new_pairing(self):
        from bluez_agent import Agent, Reject

        def events():
            self.burst()
            self.quiet(5)
            self.return_peer()
            agent = Agent(MagicMock(), self.app)
            agent.start()
            with self.assertRaises(Reject):
                agent.RequestAuthorization(self.peer, self.app.owner)
            agent.close()

        self.visit(events, 'new-pairing')

    def test_six_round_limit_and_no_deadline_extension(self):
        def events():
            began = self.app.began
            for _ in range(6):
                self.quiet(5)
                self.return_peer()
            self.burst()
            self.assertEqual(self.app.began, began)
            self.assertLess(self.app.ad.props['Timeout'], 240)

        self.visit(events, 'complete')
        self.device.Disconnect.assert_not_called()
        self.assertEqual(self.app.sleep.number, 6)
