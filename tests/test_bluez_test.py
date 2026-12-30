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

    def test_short_name_changes_only_name_and_traces_request(self):
        short = lab.Application(self.bus, MagicMock(), self.before, 'steady60', False, 90, 14)
        normal = self.app('steady60')
        self.assertEqual(len(short.ad.props['LocalName'].encode('ascii')), 14)
        self.assertEqual(len(normal.ad.props['LocalName'].encode('ascii')), 16)
        self.assertEqual(short.ad.props, {**normal.ad.props, 'LocalName': 'Lumo test move'})
        with patch('builtins.print') as output:
            short.trace_ad()
        output.assert_called_once_with(
            'trace ad flags_bytes=auto(0|3) uuid_ad_bytes=6 appearance_ad_bytes=4 '
            'name_bytes=14 name_ad_bytes=16 name_location=unknown', flush=True)

    def test_trace_from_first_connection_and_early_down(self):
        app = self.app('steady60')
        peer = '/org/bluez/hci0/dev_12_34_56_78_90_AB'
        other = '/org/bluez/hci0/dev_00_11_22_33_44_55'
        app.began = 1
        app.loop = MagicMock()
        lines = []
        with patch.object(lab, 'trace', lines.append), patch.object(lab, 'log'), \
                patch.object(lab.GLib, 'timeout_add'), patch.object(lab, 'utc_ms') as utc:
            app.changed(lab.DEVICE, {'Connected': True}, [], peer)
            self.assertFalse(lines)
            app.on_air = True
            utc.return_value = 1000
            app.changed(lab.DEVICE, {'Connected': True}, [], peer)
            app.changed(lab.DEVICE, {'Connected': True}, [], peer)
            app.disconnected('org.bluez.Reason.Remote', 'private', other, app.owner)
            app.disconnected('org.bluez.Reason.Remote', 'private', peer, ':9.9')
            utc.return_value = 1023
            app.changed(lab.DEVICE, {'Connected': False}, [], peer)
            utc.return_value = 1035
            app.disconnected('org.bluez.Reason.Remote', 'private', peer, app.owner)
            app.disconnect_timeout()
        self.assertEqual(lines, ['link up utc_ms=1000',
                                 'link down utc_ms=1023 reason=org.bluez.Reason.Remote'])
        self.assertFalse(app.guard.send.called)

    def retries(self, count):
        app = lab.Application(self.bus, MagicMock(), self.before, 'steady60', False, 90,
                              early_drops=count)
        app.began, app.on_air, app.loop = 1, True, MagicMock()
        app.agent = MagicMock()
        self.enterContext(patch.object(lab, 'log'))
        self.enterContext(patch.object(lab.GLib, 'idle_add', side_effect=lambda f: f()))
        self.enterContext(patch.object(lab.GLib, 'timeout_add'))
        return app

    def test_retries_same_peer_one_trace_per_drop_and_original_deadline(self):
        app = self.retries(3)
        peer = '/test'
        now = MagicMock(connected={peer}, devices={peer: {}}, paired=set())
        lines = []
        with patch.object(lab, 'trace', lines.append):
            for first in ('Connected', 'Disconnected', 'removed'):
                app.changed(lab.DEVICE, {'Connected': True}, [], peer)
                app.advance(now, lab.time.monotonic())
                self.assertTrue(app.on_air)
                if first == 'Connected':
                    app.changed(lab.DEVICE, {'Connected': False}, [], peer)
                elif first == 'removed':
                    app.removed(peer, [lab.DEVICE])
                app.disconnected('org.bluez.Reason.Remote', '', peer, app.owner)
                app.changed(lab.DEVICE, {'Connected': False}, [], peer)
                app.removed(peer, [lab.DEVICE])
                app.advance(now, 0)  # stale snapshot from the previous link
                self.assertIsNone(app.peer)
                self.assertIsNone(app.reason)
                self.assertEqual((app.began, app.seconds), (1, 90))
                self.assertTrue(app.on_air)
            self.assertEqual(app.early_drops, 0)
            app.changed(lab.DEVICE, {'Connected': True}, [], peer)
            app.changed(lab.DEVICE, {'Connected': False}, [], peer)
        self.assertEqual(app.reason, 'link-gone')
        self.assertEqual([s.split()[1] for s in lines], ['up', 'down'] * 3 + ['up'])
        app.guard.send.assert_not_called()

    def test_retry_before_pairing_only_and_late_timer(self):
        app = self.retries(2)
        with patch.object(lab, 'trace') as trace:
            app.changed(lab.DEVICE, {'Connected': True}, [], '/test')
            app.changed(lab.DEVICE, {'Connected': False}, [], '/test')
            token = app.pending_down
            app.changed(lab.DEVICE, {'Connected': True}, [], '/test')
            app.finish_down(token)
            self.assertTrue(app.trace_up)
            self.assertEqual(trace.call_count, 3)
            app.claim('/test')
            app.changed(lab.DEVICE, {'Paired': True}, [], '/test')
            self.assertFalse(app.on_air)
            app.changed(lab.DEVICE, {'Connected': False}, [], '/test')
            self.assertEqual(app.reason, 'link-gone')

    def test_retry_rejects_every_other_peer(self):
        self.before.devices['/known'] = {}
        for other in ('/known', '/new'):
            app = self.retries(2)
            with patch.object(lab, 'trace'):
                app.changed(lab.DEVICE, {'Connected': True}, [], '/test')
                app.changed(lab.DEVICE, {'Connected': False}, [], '/test')
                app.changed(lab.DEVICE, {'Connected': True}, [], other)
            self.assertEqual(app.reason, 'foreign')

    def test_trace_pair_and_secure_once_known_forbidden(self):
        app = self.app('steady60')
        peer = '/org/bluez/hci0/dev_fixture'
        old = '/org/bluez/hci0/dev_old'
        app.before.devices[old] = {}
        app.began, app.on_air = 1, True
        current = MagicMock(connected={peer}, devices={peer: {}})
        agent = lab.Agent(self.bus, app)
        agent.start()
        lines = []
        with patch.object(lab, 'trace', lines.append), patch.object(lab, 'log'), \
                patch.object(lab, 'state', return_value=current), patch.object(lab.GLib, 'idle_add'), \
                patch.object(lab, 'utc_ms', side_effect=[1000, 1001, 1004, 1100]):
            app.changed(lab.DEVICE, {'Connected': True}, [], peer)
            agent.RequestAuthorization(peer, app.owner)
            agent.RequestAuthorization(peer, app.owner)
            current.devices[peer] = dict(Paired=True, Bonded=True)
            for _ in range(2):
                app.reports[1].ReadValue({'device': peer}, app.owner)
            app.disconnected('org.bluez.Reason.Local', 'private', peer, app.owner)
            app.changed(lab.DEVICE, {'Connected': True}, [], old)
        self.assertEqual(app.reason, 'foreign')
        self.assertEqual(lines, ['link up utc_ms=1000', 'pairing started utc_ms=1001',
                                 'encrypted utc_ms=1004',
                                 'link down utc_ms=1100 reason=org.bluez.Reason.Local'])

    def test_dry_never_sends(self):
        for role in lab.KINDS:
            with self.subTest(role=role):
                app = self.app(role, True)
                objects = app.GetManagedObjects(app.owner)
                msg = lab.dbus.lowlevel.MethodCallMessage(lab.BLUEZ, '/', lab.SERVER, 'Example')
                msg.append(objects, signature='a{oa{sa{sv}}}')
                msg.append(app.ad.props, signature='a{sv}')
                self.assertEqual(app.ad.props['Timeout'], 5)
                for ad in (app.ad, self.app(role).ad):
                    for key in ('MinInterval', 'MaxInterval'):
                        self.assertIsInstance(ad.props[key], lab.dbus.UInt32)
                        self.assertEqual(ad.props[key], 30)
                    self.assertNotIn('Discoverable', ad.props)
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
            app.advance(current, lab.time.monotonic())
            self.assertEqual(app.sent, 0)
            app.began = 1
            app.reports[1].ReadValue({'device': peer}, app.owner)
            self.assertTrue(app.claimed)
            app.guard.send.assert_called_once_with(peer.encode())
            current.connected = {peer, '/second'}
            with patch.object(lab, 'log'):
                self.assertFalse(app.advance(current, lab.time.monotonic()))
            self.assertEqual(app.sent, 0)

    def test_agent_refuses_unrelated_devices(self):
        from bluez_agent import Agent, Reject
        app = self.app('mouse')
        visitor = '/org/bluez/hci0/dev_fixture'
        old = '/org/bluez/hci0/dev_previous'
        app.before.devices[old] = {}
        agent = Agent(self.bus, app)
        agent.start()
        self.assertEqual(agent.capability, 'NoInputNoOutput')
        with self.assertRaises(Reject):
            agent.RequestAuthorization(visitor, app.owner)
        app.began = 10
        current = MagicMock(connected={visitor}, devices={visitor: {}})
        with patch.object(lab, 'state', return_value=current), patch.object(lab.GLib, 'idle_add'):
            for device, sender in ((old, app.owner), (visitor, ':1.99')):
                with self.assertRaises(Reject):
                    agent.RequestAuthorization(device, sender)
            agent.RequestAuthorization(visitor, app.owner)
            with self.assertRaises(Reject):
                agent.AuthorizeService(visitor, 'unrelated', app.owner)
            current.connected.add(old)
            with self.assertRaises(Reject):
                agent.RequestAuthorization(visitor, app.owner)
        agent.close()
        key = Agent(self.bus, self.app('keyboard'))
        key.start()
        self.assertEqual(key.capability, 'KeyboardOnly')
        with self.assertRaises(Reject):
            key.RequestAuthorization(visitor, app.owner)
        key.close()

    def test_steady_runs_whole_blocks(self):
        app = self.app('steady')
        app.started = app.block = app.next_report = 1
        app.valid_until = 100
        val = app.reports[1]
        val.subscribed = True
        blocks = []
        with patch.object(lab.time, 'monotonic') as now, patch.object(lab, 'log', blocks.append), \
                patch.object(val, 'PropertiesChanged'):
            for i in range(5500):
                now.return_value = 1.00001 + (i/60 if i < 1800 else 30+(i-1800)/125)
                self.assertTrue(app.steady())
            self.assertEqual(app.sent, 5500)
            self.assertEqual(len(blocks), 55)
            now.return_value = 61
            self.assertFalse(app.steady())

    def test_steady_max_gap_after_send(self):
        app = self.timed()
        app.sent, app.valid_until = 1798, 100
        lines = []
        # Skip a second at the rate change. The last send finishes 80 ms
        # after its predecessor even though it started just 8 ms later.
        with patch.object(lab.time, 'monotonic') as now, \
                patch.object(lab.time, 'monotonic_ns') as stamp, \
                patch.object(lab, 'log', lines.append):
            def send(_):
                stamp.return_value = round(now.return_value * 1e9)
                if app.sent == 1802:
                    stamp.return_value += 72_000_000
                return True
            app.reports[1].send = send
            for now.return_value in (39.966667, 39.983334, 41, 41.008, 41.016):
                self.assertTrue(app.steady())
            app.stop(False, 'signal')
        self.assertEqual(stamp.call_count, 5)
        self.assertIn('steady max_gap_60hz_ms=16.667 max_gap_125hz_ms=80.000', lines)

    def test_steady60_one_utc_line_per_second(self):
        app = self.timed('steady60')
        app.valid_until = 100
        app.latest = MagicMock(devices={app.peer: {}})
        self.assertEqual(app.layout, self.app('steady').layout)
        reports, lines = [], []
        def send(value):
            reports.append(value)
            return True
        app.reports[1].send = send
        with patch.object(lab.time, 'monotonic') as now, \
                patch.object(lab.time, 'monotonic_ns') as stamp, \
                patch.object(lab.time, 'time_ns') as utc, patch.object(lab, 'log', lines.append):
            for i in range(3601):
                now.return_value = 10.00001 + i/60
                stamp.return_value = round(now.return_value * 1e9)
                utc.return_value = 1_790_000_000_000_000_000 + round(i/60 * 1e9)
                if i == 61:
                    app.latest.devices[app.peer]['ConnectionInterval'] = 12
                self.assertEqual(app.steady(), i < 3600)
            self.assertEqual(stamp.call_count, 3600)
        self.assertEqual(app.reason, 'complete')
        self.assertEqual(reports, [lab.steady_report(i) for i in range(3600)])
        self.assertEqual(sum(int.from_bytes(r[1:2], signed=True) for r in reports), 0)
        self.assertEqual(len(lines), 61)
        for second, line in enumerate(lines[:-1], 1):
            self.assertEqual(line, f'steady60 utc_ms={1790000000000+second*1000} '
                             f'second={second} total={second*60} max_gap_ms=16.667 '
                             f'second_gap_ms=16.667 interval={"unknown" if second == 1 else 12}')

    def timed(self, kind='steady'):
        app = self.app(kind)
        app.manager = MagicMock()
        app.peer = '/org/bluez/hci0/dev_fixture'
        app.began = app.started = app.rate_time = app.next_report = app.block = 10
        app.valid_until = 12
        app.claimed = True
        app.reports[1].subscribed = True
        app.reports[1].PropertiesChanged = MagicMock()
        return app

    def test_async_state_does_not_block_reports(self):
        with patch.object(lab.time, 'monotonic') as now, patch.object(lab, 'log') as log:
            app = self.timed()
            now.return_value = 10
            self.assertTrue(app.steady())
            self.assertTrue(app.tick())
            now.return_value = 11.1
            self.assertTrue(app.tick())
            self.assertTrue(app.steady())
            self.assertEqual(app.sent, 2)
            app.manager.GetManagedObjects.assert_called_once()
            kw = app.manager.GetManagedObjects.call_args.kwargs
            self.assertEqual(kw['timeout'], 2)
            current = MagicMock(connected={app.peer}, paired={app.peer},
                                devices={app.peer: {'Bonded': True}})
            with patch.object(lab, 'snapshot', return_value=current):
                kw['reply_handler']({})
            self.assertEqual(app.seen, 1)
            self.assertEqual(app.valid_until, 12)
            self.assertIsNone(app.check_at)
            now.return_value = 12
            self.assertFalse(app.steady())
            self.assertEqual(app.reason, 'state-stale')
            self.assertIn('submitted_hz', str(log.call_args_list))
            self.assertIn('bluez_fence_hz', str(log.call_args_list))
            self.assertFalse(self.bus.get_object.return_value.GetManagedObjects.called)

    def test_disconnect_reason_for_claimed_peer_only(self):
        app = self.timed()
        app.connected_at = 10
        app.last_send_ns = {60: 37_520_000_000}
        app.loop = MagicMock()
        lines = []
        reason = 'org.bluez.Reason.Remote'
        message = 'Connection terminated by remote user'
        with patch.object(lab, 'log', lines.append), \
                patch.object(lab.time, 'monotonic', return_value=37.6), \
                patch.object(lab.time, 'monotonic_ns', return_value=37_600_000_000), \
                patch.object(lab.GLib, 'timeout_add') as timer:
            app.disconnected(reason, message, '/other', app.owner)
            app.disconnected(reason, message, app.peer, ':1.99')
            app.claimed = False
            app.disconnected(reason, message, app.peer, app.owner)
            app.claimed = True
            self.assertEqual(lines, [])
            app.changed(lab.DEVICE, {'Connected': False}, [], app.peer)
            timer.assert_called_once_with(200, app.disconnect_timeout)
            app.loop.quit.assert_not_called()
            app.disconnected(reason, message + ' 12:34:56:78:90:AB', app.peer, app.owner)
            app.disconnected(reason, message, app.peer, app.owner)
            app.loop.quit.assert_called_once()
        self.assertEqual([s for s in lines if s.startswith('disconnected ')], [
            'disconnected reason=org.bluez.Reason.Remote '
            'message="Connection terminated by remote user [peer]" '
            'connected_ms=27600.0 last_send_ms=80.0'])
        self.assertNotIn(app.peer, ''.join(lines))
        self.assertNotIn('12:34', ''.join(lines))

    def test_single_reason_at_interrupted_block(self):
        for reason in ('suspended', 'unsubscribed', 'link-gone', 'foreign',
                       'state-stale', 'dbus-slow', 'bond-lost'):
            with self.subTest(reason=reason), patch.object(lab.time, 'monotonic', return_value=40.4), \
                    patch.object(lab, 'log') as log:
                app = self.timed()
                app.sent = 1834
                app.valid_until = 42
                if reason == 'suspended':
                    app.suspended = True
                elif reason == 'unsubscribed':
                    app.reports[1].StopNotify(app.owner)
                elif reason == 'link-gone':
                    app.changed(lab.DEVICE, {'Connected': False}, [], app.peer)
                elif reason == 'foreign':
                    app.changed(lab.DEVICE, {'Connected': True}, [], '/other')
                elif reason == 'state-stale':
                    app.valid_until = 40
                elif reason == 'bond-lost':
                    app.changed(lab.DEVICE, {'Bonded': False}, [], app.peer)
                else:
                    app.check_at = 38
                    self.assertFalse(app.tick())
                self.assertFalse(app.steady())
                self.assertFalse(app.stop(True, 'late-error'))
                self.assertEqual(app.reason, reason)
                ends = [c.args[0] for c in log.call_args_list if c.args[0].startswith('end ')]
                self.assertEqual(ends, [f'end reason={reason} sent=1834'])
                app.reports[1].PropertiesChanged.assert_not_called()

    def test_foreign_connection_veto_survives_late_reply(self):
        with patch.object(lab.time, 'monotonic', return_value=10), patch.object(lab, 'log'):
            app = self.timed()
            app.tick()
            app.changed(lab.DEVICE, {'Connected': True}, [], '/second')
            app.manager.GetManagedObjects.call_args.kwargs['reply_handler']({})
            self.assertFalse(app.steady())
            self.assertEqual(app.reason, 'foreign')
            self.assertEqual(app.sent, 0)
