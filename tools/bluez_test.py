#!/usr/bin/python3 -B
# SPDX-License-Identifier: GPL-2.0-or-later
"""One temporary BlueZ test peripheral. No adapter setting changes.
Run from tools via python3 -B bluez_test.py mouse --dry-run. The live
procedure and limits are in docs/bluez-test.md. No peer identifier is logged.
"""
import argparse
import contextlib
import fcntl
import os
import re
import signal
import socket
import sys
import termios
import time

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib, GLibUnix

from bluez_guard import DEVICE, snapshot, require_ready, cleanup_allowed
from bluez_layouts import layout, steady_report
from bluez_agent import Agent
from bluez_sleep import SleepRounds

BLUEZ = 'org.bluez'
MANAGER = 'org.freedesktop.DBus.ObjectManager'
PROPS = 'org.freedesktop.DBus.Properties'
SERVER = 'org.bluez.GattManager1'
ADV = 'org.bluez.LEAdvertisement1'
ADMAN = 'org.bluez.LEAdvertisingManager1'
SERVICE = 'org.bluez.GattService1'
CHAR = 'org.bluez.GattCharacteristic1'
DESC = 'org.bluez.GattDescriptor1'
APP = '/org/lumo/fixture'
BEACON = '/org/lumo/beacon'
BASE = '0000{}-0000-1000-8000-00805f9b34fb'
TIMED = ('steady', 'steady60')
KINDS = ('mouse', 'plain-mouse', 'controller', 'remote', 'keyboard', 'reordered', *TIMED,
         'no-code', 'alternate', 'no-name', 'long-name', 'scan-name',
         'battery', 'sleep', 'vanish', 'heart-rate', 'speaker')
START = time.monotonic()
INTERVAL_MS = 30


def log(message):
    print(f'{time.monotonic() - START:6.2f}s {message}', flush=True)


def trace(message):
    print(f'trace {message}', flush=True)


def utc_ms():
    return time.time_ns() // 1_000_000


def error_text(exc):
    if isinstance(exc, dbus.DBusException):
        msg = f'{exc.get_dbus_name()}: {exc.get_dbus_message()}'
    elif isinstance(exc, ValueError):
        msg = str(exc)
    else:
        return type(exc).__name__
    return re.sub(r'(?i)(?:[a-f0-9]{2}[:_-]){5}[a-f0-9]{2}', '[peer]', msg)


def state(bus):
    obj = bus.get_object(BLUEZ, '/', introspect=False)
    return snapshot(dbus.Interface(obj, MANAGER).GetManagedObjects(timeout=3))


class Denied(dbus.DBusException):
    _dbus_error_name = 'org.bluez.Error.NotAuthorized'


class Unknown(dbus.DBusException):
    _dbus_error_name = 'org.freedesktop.DBus.Error.UnknownProperty'


def binary(data):
    return dbus.ByteArray(data)


def strings(items):
    return dbus.Array(items, signature='s')


class Node(dbus.service.Object):
    def __init__(self, app, path, iface, **items):
        self.app, self.path = app, dbus.ObjectPath(path)
        self.iface, self.props = iface, dbus.Dictionary(items, signature='sv')
        super().__init__(app.bus, self.path)

    def check(self, sender):
        if sender != self.app.owner:
            raise Denied('BlueZ only')

    @dbus.service.method(PROPS, in_signature='s', out_signature='a{sv}', sender_keyword='sender')
    def GetAll(self, iface, sender=None):
        self.check(sender)
        if iface != self.iface:
            raise Unknown()
        return self.props

    @dbus.service.method(PROPS, in_signature='ss', out_signature='v', sender_keyword='sender')
    def Get(self, iface, key, sender=None):
        self.check(sender)
        if iface != self.iface or key not in self.props:
            raise Unknown()
        return self.props[key]


class Advertisement(Node):
    @dbus.service.method(ADV, in_signature='', out_signature='', sender_keyword='sender')
    def Release(self, sender=None):
        self.check(sender)
        self.app.on_air = False
        if self.app.peer is None:
            self.app.stop(reason='released')


class Reference(Node):
    def __init__(self, app, char, rid):
        self.value = bytes((rid, 1))
        super().__init__(app, str(char.path) + '/reference', DESC,
                         UUID=BASE.format('2908'), Characteristic=char.path, Flags=strings(['read']))

    @dbus.service.method(DESC, in_signature='a{sv}', out_signature='ay', sender_keyword='sender')
    def ReadValue(self, options, sender=None):
        self.check(sender)
        self.app.accept(options, False)
        return binary(self.value[int(options.get('offset', 0)):])


class Value(Node):
    def __init__(self, app, service, index, uuid, data, flags, protected):
        self.value, self.uuid = data, uuid
        self.protected, self.subscribed = protected, False
        super().__init__(app, f'{service.path}/c{index}', CHAR, UUID=BASE.format(uuid),
                         Service=service.path, Flags=strings(flags))

    @dbus.service.method(CHAR, in_signature='a{sv}', out_signature='ay', sender_keyword='sender')
    def ReadValue(self, options, sender=None):
        self.check(sender)
        if 'read' not in self.props['Flags']:
            raise Denied()
        self.app.accept(options, self.protected)
        return binary(self.value[int(options.get('offset', 0)):])

    @dbus.service.method(CHAR, in_signature='aya{sv}', out_signature='', sender_keyword='sender')
    def WriteValue(self, data, options, sender=None):
        self.check(sender)
        if self.uuid != '2a4c' or bytes(data) not in (b'\0', b'\1') or options.get('offset'):
            raise Denied()
        self.app.accept(options, self.protected)
        self.app.suspended = data[0] == 0

    @dbus.service.method(CHAR, in_signature='', out_signature='', sender_keyword='sender')
    def StartNotify(self, sender=None):
        self.check(sender)
        if self.app.dry or 'notify' not in self.props['Flags']:
            raise Denied()
        self.subscribed = True
        if self.app.sleep and self is self.app.reports[1]:
            self.app.sleep.subscription(time.monotonic())

    @dbus.service.method(CHAR, in_signature='', out_signature='', sender_keyword='sender')
    def StopNotify(self, sender=None):
        self.check(sender)
        self.subscribed = False
        if self.app.sleep and self is self.app.reports[1]:
            self.app.sleep.subscription(None)

    @dbus.service.signal(PROPS, signature='sa{sv}as')
    def PropertiesChanged(self, iface, changes, invalidated):
        pass

    def send(self, value):
        self.value = value
        if not self.subscribed:
            return False
        self.PropertiesChanged(CHAR, {'Value': binary(value)}, [])
        if self.app.kind not in TIMED:
            self.app.last_send_ns[0] = time.monotonic_ns()
        return True


class Application(dbus.service.Object):
    def __init__(self, bus, guard, before, kind, dry, seconds, name_bytes=16, early_drops=0):
        self.bus, self.guard, self.before = bus, guard, before
        self.owner = bus.get_name_owner(BLUEZ)
        self.kind, self.dry = kind, dry
        self.sleep = SleepRounds(self, log) if kind == 'sleep' and not dry else None
        self.seconds = 5 if dry else seconds
        self.loop = GLib.MainLoop()
        self.on_air = self.registered = self.suspended = self.claimed = False
        self.peer = None
        self.name_bytes = name_bytes
        self.early_drops = 0 if dry else early_drops
        self.retry_at = self.pending_down = None
        # A timing observation cannot authorize GATT or bond cleanup.
        self.trace_peer = self.down_stamp = None
        self.trace_up = self.trace_pair = self.trace_secure = False
        self.failed = True
        self.sent = self.batteries = self.step = self.cycles = 0
        self.pending = []
        self.nodes, self.reports = [], {}
        self.began = self.next_report = self.connected_at = None
        self.started = self.block = None
        self.valid_until = 0
        self.check_at = self.reason = self.latest = None
        self.rate_time = None
        self.rate_sent = self.rate_seen = self.seen = 0
        self.last_send_ns = {}
        self.max_gap_ns = {60: 0, 125: 0}
        self.second = self.second_gap_ns = 0
        self.goal = 3600 if kind == 'steady60' else 5500
        self.connected_notice = None
        self.disconnect_seen = False
        self.manager = dbus.Interface(bus.get_object(self.owner, '/', introspect=False), MANAGER)
        self.instance = bus.get_object(BLUEZ, before.adapter, introspect=False)
        self.gatt = dbus.Interface(self.instance, SERVER)
        self.adman = dbus.Interface(self.instance, ADMAN)
        super().__init__(bus, APP)
        self.configure()

    def service(self, uuid):
        service = Node(self, f'{APP}/s{uuid}', SERVICE, UUID=BASE.format(uuid),
                       Primary=dbus.Boolean(True))
        self.nodes.append(service)
        return service

    def char(self, service, uuid, data, flags='read', *, secure=True):
        flags = flags.split()
        if secure:
            level = 'encrypt-authenticated' if self.kind == 'keyboard' else 'encrypt'
            flags.append(level + ('-read' if 'read' in flags else '-write'))
        val = Value(self, service, len(self.nodes), uuid, data, flags, secure)
        self.nodes.append(val)
        return val

    def configure(self):
        kind = self.kind
        self.hid = kind not in ('heart-rate', 'speaker')
        role = kind if kind in ('plain-mouse', 'keyboard', 'controller', 'remote',
                                'reordered', 'alternate', 'no-code', 'steady') else 'mouse'
        self.layout = f = layout('steady' if kind in TIMED else role)
        label = f.name
        appearance = f.appearance
        if self.hid:
            svc = self.service('1812')
            self.char(svc, '2a4a', b'\x11\x01\x00\x02')
            self.char(svc, '2a4b', f.report_map)
            self.char(svc, '2a4c', b'', 'write-without-response')
            for rid, neutral in f.neutral.items():
                val = self.char(svc, '2a4d', neutral, 'read notify')
                self.nodes.append(Reference(self, val, rid))
                self.reports[rid] = val
            self.char(self.service('180a'), '2a50', f.pnp)
            uuids = ['1812', '180f']
        elif kind == 'heart-rate':
            label, appearance = 'Lumo test pulse', 0x0340
            self.char(self.service('180d'), '2a37', bytes((0, 70)), 'read notify', secure=False)
            uuids = ['180d', '180f']
        else:
            label, appearance = 'Lumo test speaker', 0x0841
            uuids = ['180f']  # Appearance filter only. No audio profile or endpoint.
        battery = 100 if kind == 'battery' else 80
        self.battery = self.char(self.service('180f'), '2a19', bytes([battery]), 'read notify')
        props = dict(Type='broadcast' if self.dry else 'peripheral',
                     ServiceUUIDs=strings([BASE.format(u) for u in uuids]),
                     Appearance=dbus.UInt16(appearance), Timeout=dbus.UInt16(self.seconds),
                     MinInterval=dbus.UInt32(INTERVAL_MS), MaxInterval=dbus.UInt32(INTERVAL_MS))
        if kind == 'long-name':
            label = 'Lumo test été à la côte · clavier et souris de démonstration'
        if self.name_bytes == 14:
            props['LocalName'] = 'Lumo test move'
        elif kind != 'no-name':
            props['LocalName'] = label
        self.ad = Advertisement(self, BEACON, ADV, **props)

    def trace_ad(self):
        # Count the requested AD structures including length and type.
        # D-Bus does not return the final split, shortening or flags.
        props = self.ad.props
        name = len(props.get('LocalName', '').encode('utf-8'))
        trace(f'ad flags_bytes=auto(0|3) uuid_ad_bytes={2+2*len(props["ServiceUUIDs"])} '
              f'appearance_ad_bytes=4 name_bytes={name} name_ad_bytes={name+2 if name else 0} '
              f'name_location={"unknown" if name else "absent"}')

    def link_notice(self, path):
        if self.pending_down is not None and path == self.trace_peer:
            self.finish_down(self.pending_down)
        if (not self.on_air or self.dry or self.reason or self.began is None or
                not path or path in self.before.devices or self.trace_up or
                self.trace_peer not in (None, path) or self.peer not in (None, path)):
            return
        self.trace_peer = path
        self.trace_up = True
        if self.early_drops or self.retry_at is not None:
            self.retry_at = time.monotonic()
        self.trace_pair = self.trace_secure = False
        self.down_stamp = None
        trace(f'link up utc_ms={utc_ms()}')

    def pairing_notice(self, path):
        if self.trace_up and path == self.trace_peer and not self.trace_pair:
            self.trace_pair = True
            trace(f'pairing started utc_ms={utc_ms()}')

    def link_gone(self, path, reason):
        if self.trace_up and path == self.trace_peer:
            self.pending_down = None
            self.trace_up = False
            stamp = self.down_stamp if self.down_stamp is not None else utc_ms()
            trace(f'link down utc_ms={stamp} reason={reason}')
        return False

    def finish_down(self, token):
        if self.pending_down is token:
            self.link_gone(self.trace_peer, 'no-signal')
        return False

    def early_down(self, path):
        # Keep the first Device1 path pinned even if BlueZ removes the
        # unpaired object. Count all notices for one link as a single drop.
        if self.reason or self.claimed or path != self.trace_peer or self.retry_at is None:
            return False
        if self.pending_down is not None or not self.trace_up:
            return True
        if not self.early_drops or self.trace_secure or not self.on_air:
            return False
        self.early_drops -= 1
        self.retry_at = time.monotonic()
        self.down_stamp = utc_ms()
        self.pending_down = object()
        GLib.timeout_add(200, self.finish_down, self.pending_down)
        self.peer = self.connected_at = self.connected_notice = None
        self.suspended = False
        for value in [*self.reports.values(), self.battery]:
            value.subscribed = False
        if hasattr(self, 'agent'):
            self.agent.cancel()
        return True

    def paired(self, values):
        if self.early_drops and (values.get('Paired') or values.get('Bonded')):
            self.early_drops = 0
            GLib.idle_add(self.withdraw)

    def removed(self, path, ifaces):
        if DEVICE in ifaces and path in (self.peer, self.trace_peer) and not self.early_down(path):
            self.stop(True, 'link-gone')

    @dbus.service.method(MANAGER, in_signature='', out_signature='a{oa{sa{sv}}}', sender_keyword='sender')
    def GetManagedObjects(self, sender=None):
        if sender != self.owner:
            raise Denied()
        return {n.path: {n.iface: n.props} for n in self.nodes}

    def accept(self, options, protected):
        path = options.get('device')
        if self.dry or self.reason or self.began is None or not path or str(path) in self.before.devices:
            raise Denied()
        path = str(path)
        # Initial authorization always checks live state. During timed motion
        # use only the already authenticated peer and a current snapshot.
        if self.kind in TIMED and self.started is not None:
            if self.reason or self.latest is None or time.monotonic() >= self.valid_until:
                raise Denied()
            now = self.latest
        else:
            now = state(self.bus)
        if (now.connected != {path} or (self.peer and self.peer != path)
                or self.trace_peer not in (None, path)):
            self.stop(True, 'foreign')
            raise Denied()
        self.claim(path)
        values = now.devices[path]
        self.paired(values)
        if protected and self.trace_up and self.trace_peer == path and not self.trace_secure:
            self.trace_secure = True
            trace(f'encrypted utc_ms={utc_ms()}')
        if self.sleep and self.claimed and not self.sleep.check(now):
            raise Denied()
        if protected and values.get('Paired') and values.get('Bonded') and not self.claimed:
            if self.sleep and not self.sleep.identify(now):
                raise Denied()
            self.guard.send(str(path).encode('ascii'))
            self.claimed = True
            self.next_report = time.monotonic() + 1
            log('one encrypted, bonded test peer confirmed')

    def claim(self, path):
        self.link_notice(path)
        if self.peer is None:
            self.peer = path
            self.connected_at = (self.connected_notice[1] if self.connected_notice and
                                 self.connected_notice[0] == path else time.monotonic())
            if not self.early_drops:
                GLib.idle_add(self.withdraw)

    def disconnected(self, reason, message, path, sender):
        if self.dry or sender != self.owner or path in self.before.devices:
            return
        if not re.fullmatch(r'org\.bluez\.Reason\.[A-Za-z]+', reason):
            reason = 'unrecognized'
        retry = self.early_down(path)
        self.link_gone(path, reason)
        if not retry and self.retry_at is not None and path == self.trace_peer and not self.claimed:
            self.stop(False, 'link-gone')
        if not self.claimed or self.disconnect_seen or not self.peer or path != self.peer:
            return
        self.disconnect_seen = True
        now = time.monotonic_ns()
        connected = (now / 1e9 - self.connected_at) * 1000
        last = (f'{(now-max(self.last_send_ns.values()))/1e6:.1f}'
                if self.last_send_ns else 'none')
        plain = ' '.join(str(message).split())
        plain = re.sub(r'(?i)(?:[a-f0-9]{2}[:._-]?){5}[a-f0-9]{2}', '[peer]', plain)
        log(f'disconnected reason={reason} message="{plain[:160]}" '
            f'connected_ms={connected:.1f} last_send_ms={last}')
        if self.reason:
            self.loop.quit()

    def disconnect_timeout(self):
        self.link_gone(self.trace_peer, 'no-signal')
        if self.claimed and not self.disconnect_seen:
            log('disconnected reason=no-signal')
        self.loop.quit()
        return False

    def withdraw(self):
        if self.on_air:
            self.on_air = False
            try:
                self.adman.UnregisterAdvertisement(self.ad.path, timeout=2)
            except dbus.DBusException as e:
                if e.get_dbus_name() != 'org.bluez.Error.DoesNotExist':
                    log(error_text(e))
                    self.stop(True, 'withdraw')
        return False

    def advertise(self, accepted, seconds):
        self.ad.props['Timeout'] = dbus.UInt16(seconds)
        self.adman.RegisterAdvertisement(self.ad.path, dbus.Dictionary({}, signature='sv'),
            reply_handler=accepted, error_handler=self.rejected, timeout=6)

    def disconnect(self, current):
        # Only sleep can request this, on the exact encrypted-read claim.
        if (not self.sleep or not self.claimed or current.connected != {self.peer}
                or not cleanup_allowed(self.before, current, self.peer)):
            return self.stop(True, 'unsafe-disconnect')
        device = self.bus.get_object(self.owner, self.peer, introspect=False)

        def failed(exc):
            if exc.get_dbus_name() != 'org.bluez.Error.NotConnected':
                log(error_text(exc))
                self.stop(True, 'disconnect-error')

        dbus.Interface(device, DEVICE).Disconnect(reply_handler=lambda: None,
                                                 error_handler=failed, timeout=5)
        return True

    def stop(self, failed=False, reason='error'):
        if self.reason is not None:
            return False
        if self.sleep:
            self.sleep.finish(reason)
            if reason == 'deadline':
                failed = True
        if self.kind in TIMED and not self.dry:
            if reason == 'deadline' and self.sent < self.goal:
                failed = True
                reason = ('link-gone' if not self.peer else 'unsubscribed' if not
                          self.reports[1].subscribed else 'deadline')
            self.rate(time.monotonic(), final=True)
            if self.kind == 'steady':
                log(f'steady max_gap_60hz_ms={self.max_gap_ns[60]/1e6:.3f} '
                    f'max_gap_125hz_ms={self.max_gap_ns[125]/1e6:.3f}')
        self.reason = reason
        log(f'end reason={reason} sent={self.sent}')
        if failed:
            self.failed = True
        # Connected=false or StopNotify can precede Device1.Disconnected.
        # All sending is already stopped. Drain only the late reason signal.
        if ((self.trace_up or (self.claimed and not self.disconnect_seen)) and
                reason in ('link-gone', 'unsubscribed', 'bond-lost')):
            GLib.timeout_add(200, self.disconnect_timeout)
        else:
            self.loop.quit()
        return False

    def rejected(self, error):
        log(error_text(error))
        self.stop(True, 'registration')

    def ready(self):
        self.on_air = True
        self.began = time.monotonic()
        self.failed = False
        log(f'{self.kind} advertising for up to {self.seconds}s interval_requested_ms={INTERVAL_MS}' +
            (' without connections or reports' if self.dry else ''))
        self.trace_ad()
        GLib.timeout_add(self.seconds * 1000, self.stop, False, 'deadline')
        if not self.dry:
            GLib.timeout_add(50 if self.kind == 'sleep' else 125, self.tick)

    def registered_ok(self):
        self.registered = True
        log('GATT application registered')
        try:
            self.agent.start()
            log(f'temporary agent default ({self.agent.capability})')
            current = state(self.bus)
            if current.connected or current.devices != self.before.devices:
                raise ValueError('Device state changed before advertising')
            self.advertise(self.ready, self.seconds)
        except Exception as e:
            self.rejected(e)

    def changed(self, iface, changes, invalidated, path=None):
        if iface != DEVICE or self.reason:
            return
        if changes.get('Connected') and (path in self.before.devices or
                                         (self.trace_peer and path != self.trace_peer) or
                                         (self.peer and path != self.peer)):
            self.stop(True, 'foreign')
            return
        if changes.get('Connected'):
            self.link_notice(path)
            self.connected_notice = (path, time.monotonic())
            if self.disconnect_seen and path == self.peer:
                self.connected_at = self.connected_notice[1]
                self.disconnect_seen = False
                self.last_send_ns.clear()
        if path == self.trace_peer:
            self.paired(changes)
        if ('Connected' in changes and not changes['Connected'] and self.trace_up and path == self.trace_peer
              and self.down_stamp is None):
            if self.early_down(path):
                return
            self.down_stamp = utc_ms()
            if self.sleep and self.claimed:
                GLib.timeout_add(200, self.link_gone, path, 'no-signal')
            elif not self.peer:
                self.stop(False, 'link-gone')
                return
        if path == self.peer and self.peer is not None:
            if self.claimed and any(k in changes and not changes[k] for k in ('Paired', 'Bonded')):
                self.stop(True, 'bond-lost')
            elif self.sleep and self.claimed and 'Connected' in changes:
                self.sleep.link(bool(changes['Connected']), time.monotonic())
            elif 'Connected' in changes and not changes['Connected']:
                self.stop(self.started is not None, 'link-gone')
            elif set(invalidated).intersection(('Connected', 'Paired', 'Bonded')):
                self.valid_until = 0

    def tick(self):
        # One request in flight, addressed to the original unique bus owner.
        # Never block GLib waiting for BlueZ while the motion timer is running.
        if self.reason:
            return False
        if self.check_at is not None:
            if time.monotonic() - self.check_at >= 2:
                return self.stop(True, 'dbus-slow')
            return True
        self.check_at = time.monotonic()
        previous = self.sent

        def failed(exc):
            self.check_at = None
            if not self.reason:
                log(error_text(exc))
                self.stop(True, 'dbus-slow' if isinstance(exc, dbus.DBusException) else 'state-error')

        def received(objects):
            if self.reason:
                return
            requested, self.check_at = self.check_at, None
            try:
                if time.monotonic() - requested >= 2:
                    return self.stop(True, 'dbus-slow')
                self.seen = previous
                self.advance(snapshot(objects), requested)
            except Exception as exc:
                failed(exc)
        try:
            self.manager.GetManagedObjects(reply_handler=received, error_handler=failed, timeout=2)
        except Exception as exc:
            failed(exc)
        return self.reason is None

    def advance(self, current, checked_at):
        now = time.monotonic()
        if self.early_drops or self.retry_at is not None:
            if (current.connected & self.before.devices.keys() or len(current.connected) > 1
                    or (self.trace_peer and current.connected - {self.trace_peer})):
                return self.stop(True, 'foreign')
            if self.retry_at is not None and checked_at < self.retry_at:
                return True
            if self.trace_peer:
                self.paired(current.devices.get(self.trace_peer, {}))
                if not current.connected and self.early_down(self.trace_peer):
                    return True
            if current.connected and not self.trace_peer:
                path = next(iter(current.connected))
                self.link_notice(path)
                self.paired(current.devices[path])
        self.latest = current
        if self.sleep:
            return self.sleep.advance(current, checked_at, now)
        if not current.connected:
            return self.stop(self.started is not None, 'link-gone') if self.peer else True
        if (len(current.connected) != 1 or current.connected.intersection(self.before.devices)
                or (self.trace_peer and self.trace_peer not in current.connected)
                or (self.peer and self.peer not in current.connected)):
            return self.stop(True, 'foreign')
        self.claim(next(iter(current.connected)))
        if (not self.claimed or current.paired - self.before.paired != {self.peer}
                or not current.devices[self.peer].get('Bonded') or self.suspended):
            self.valid_until = 0
            if self.started is not None:
                return self.stop(True, 'suspended' if self.suspended else 'bond-lost')
            return True
        if self.started is None and now < self.next_report:
            return True
        if self.kind in TIMED:
            self.valid_until = checked_at + 2
            if self.started is None and self.reports[1].subscribed:
                if self.began + self.seconds - now < 60:
                    log('not enough visit time for 60 seconds of motion')
                    return self.stop(True, 'deadline')
                self.started = self.block = self.rate_time = now
                log('steady60 start, 36 blocks at 60 Hz' if self.kind == 'steady60'
                    else 'steady start, 18 blocks at 60 Hz then 37 at 125 Hz')
                GLib.timeout_add(1, self.steady)
            return True
        if self.kind == 'battery' and self.battery.value != bytes([5]):
            self.batteries += int(self.battery.send(bytes([5])))
        if not self.hid or self.kind == 'no-code':
            return True
        if not self.pending:
            if self.cycles:
                return True
            self.pending = list(self.layout.events)
        if self.pending:
            rid, data = self.pending[0]
            if self.reports[rid].send(data):
                self.pending.pop(0)
                self.sent += 1
                self.next_report = now + 0.32
                if not self.pending:
                    self.cycles += 1
                    log(f'sent {self.sent} input reports')
                    if self.kind == 'vanish':
                        return self.stop(reason='vanished')
        return True

    def rate(self, now, final=False):
        if self.rate_time is None:
            return
        if self.kind == 'steady60':
            # Keep second boundaries anchored to the first tick. Do not
            # invent samples for a missed tick or infer a link interval
            # from the advertising interval or host notification rate.
            second = min(60, int(now - self.started))
            if second <= self.second and (not final or self.rate_sent == self.sent):
                return
            peer = self.latest.devices.get(self.peer, {}) if self.latest else {}
            interval = peer.get('ConnectionInterval')
            raw = interval if type(interval) is int and 0 < interval <= 65535 else 'unknown'
            log(f'steady60 utc_ms={time.time_ns()//1_000_000} second={second} '
                f'total={self.sent} max_gap_ms={self.max_gap_ns[60]/1e6:.3f} '
                f'second_gap_ms={self.second_gap_ns/1e6:.3f} interval={raw}')
            self.second, self.rate_sent, self.second_gap_ns = second, self.sent, 0
            return
        span = now - self.rate_time
        if span <= 0 or (not final and span < 1):
            return
        # A D-Bus signal has no delivery receipt. A subsequent response on
        # this connection establishes an ordering point, not an ATT ACK.
        log(f'rate span_ms={span*1000:.0f} submitted_hz={(self.sent-self.rate_sent)/span:.1f} '
            f'bluez_fence_hz={(self.seen-self.rate_seen)/span:.1f} through={self.seen}')
        self.rate_time, self.rate_sent, self.rate_seen = now, self.sent, self.seen

    def steady(self):
        if self.reason:
            return False
        now = time.monotonic()
        self.rate(now)
        if self.suspended:
            return self.stop(True, 'suspended')
        if not self.reports[1].subscribed:
            return self.stop(True, 'unsubscribed')
        if now >= self.valid_until:
            return self.stop(True, 'state-stale')
        elapsed = now - self.started
        if elapsed >= 60:
            return self.stop(self.sent != self.goal, 'complete' if self.sent == self.goal else 'dbus-slow')
        if self.sent == self.goal:
            return True
        rate = 60 if self.kind == 'steady60' or self.sent < 1800 else 125
        target = self.sent / 60 if rate == 60 else 30 + (self.sent - 1800) / 125
        if elapsed < target or now < self.next_report:
            return True
        try:
            if not self.reports[1].send(steady_report(self.sent)):
                return self.stop(True, 'unsubscribed')
            sent_ns = time.monotonic_ns()
        except Exception as e:
            log(error_text(e))
            return self.stop(True, 'dbus-error')
        # Never span the change of pace, even if the two phases start far apart.
        if rate in self.last_send_ns:
            gap = sent_ns - self.last_send_ns[rate]
            self.max_gap_ns[rate] = max(self.max_gap_ns[rate], gap)
            if self.kind == 'steady60':
                self.second_gap_ns = max(self.second_gap_ns, gap)
        self.last_send_ns[rate] = sent_ns
        # No bursts after a scheduling delay. One dispatch emits one value.
        self.sent += 1
        self.next_report = now + .5 / rate
        if self.kind == 'steady' and self.sent % 100 == 0:
            log(f'block={self.sent//100} target_hz={rate} elapsed_ms={(now-self.block)*1000:.1f} '
                f'total={self.sent} late_ms={(elapsed-target)*1000:.1f}')
            self.block = now
        return True

    def run(self):
        self.bus.add_signal_receiver(self.disconnected, signal_name='Disconnected',
            dbus_interface=DEVICE, bus_name=self.owner,
            path_keyword='path', sender_keyword='sender')
        self.bus.add_signal_receiver(self.changed, signal_name='PropertiesChanged',
            dbus_interface=PROPS, bus_name=self.owner, arg0=DEVICE, path_keyword='path')
        self.bus.add_signal_receiver(
            lambda path, ifaces: self.changed(DEVICE, ifaces[DEVICE], (), path)
            if DEVICE in ifaces else None,
            signal_name='InterfacesAdded', dbus_interface=MANAGER, bus_name=self.owner)
        self.bus.add_signal_receiver(
            self.removed,
            signal_name='InterfacesRemoved', dbus_interface=MANAGER, bus_name=self.owner)
        self.bus.add_signal_receiver(lambda name, old, new: self.stop(True, 'owner-lost')
            if new != self.owner else None, dbus_interface='org.freedesktop.DBus',
            signal_name='NameOwnerChanged', bus_name='org.freedesktop.DBus', arg0=BLUEZ)
        for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
            GLibUnix.signal_add(GLib.PRIORITY_HIGH, sig, lambda: self.stop(False, 'signal'))
        GLib.timeout_add_seconds(14, lambda: self.stop(True, 'registration') if not self.on_air and not self.peer else False)
        try:
            self.gatt.RegisterApplication(dbus.ObjectPath(APP), dbus.Dictionary({}, signature='sv'),
                reply_handler=self.registered_ok, error_handler=self.rejected, timeout=7)
            self.loop.run()
        finally:
            if not self.reason:
                self.stop(True, 'exception')
            self.withdraw()
            if self.registered:
                self.gatt.UnregisterApplication(dbus.ObjectPath(APP), timeout=3)
                log('GATT application unregistered')
            log(f'total input={self.sent} battery={self.batteries}')
        return int(self.failed)


def worker(guard, before, daemon, args):
    DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus(private=True)
    try:
        current = state(bus)
        require_ready(current)
        if (bus.get_name_owner(BLUEZ) != daemon or current.settings != before.settings
                or current.devices != before.devices):
            raise ValueError('Bluetooth state changed before registration')
        app = Application(bus, guard, current, args.role, args.dry_run, args.seconds,
                          args.name_bytes, args.early_drops)
        guard.setblocking(False)

        def lost(*_):
            return app.stop(True, 'guard')

        GLib.io_add_watch(guard.fileno(), GLib.PRIORITY_HIGH,
                          GLib.IO_HUP | GLib.IO_ERR, lost)
        with contextlib.closing(dbus.SystemBus(private=True)) as agents:
            app.agent = Agent(agents, app)
            try:
                return app.run()
            finally:
                app.agent.close()
                log('temporary agent unregistered')
    finally:
        bus.close()


def kde_owner():
    # AgentManager1 has no operation to query or call the previous agent.
    # Check daemon continuity without requesting a pairing or activating KDE.
    try:
        with contextlib.closing(dbus.SessionBus(private=True)) as bus:
            if bus.name_has_owner('org.kde.kded6'):
                return bus.get_name_owner('org.kde.kded6')
    except dbus.DBusException:
        pass
    return None


def monitor(args):
    # No inherited BlueZ connection. The supervisor never registers anything.
    # Closing the worker bus drops its objects even on an unhandled exception.
    kde = kde_owner()
    saved = None
    if args.role == 'keyboard' and not args.dry_run:
        if not sys.stdin.isatty():
            raise ValueError('Keyboard pairing needs a private interactive terminal')
        saved = termios.tcgetattr(sys.stdin.fileno())
    with contextlib.closing(dbus.SystemBus(private=True)) as bus:
        daemon = bus.get_name_owner(BLUEZ)
        before = state(bus)
        require_ready(before)
        log(f'before {before!r}')
    parent, child = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    pid = os.fork()
    if not pid:
        parent.close()
        try:
            status = worker(child, before, daemon, args)
        except BaseException as e:
            log(error_text(e))
            status = 1
        os._exit(status)
    child.close()
    deadline = time.monotonic() + (16 if args.dry_run else min(300, args.seconds + 12))

    def cancel(*_):
        nonlocal deadline
        deadline = min(deadline, time.monotonic() + 3)
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)

    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(sig, cancel)
    timed_out = False
    while True:
        done, result = os.waitpid(pid, os.WNOHANG)
        if done:
            break
        if time.monotonic() >= deadline:
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
            timed_out = True
            log("end reason=watchdog")
            _, result = os.waitpid(pid, 0)
            break
        time.sleep(0.05)
    if os.WIFSIGNALED(result) and not timed_out:
        log('end reason=worker-signal')
    if saved is not None:
        termios.tcsetattr(sys.stdin.fileno(), termios.TCSANOW, saved)
    path = parent.recv(512).decode('ascii')
    parent.close()
    if kde:
        if kde_owner() == kde:
            log('KDE daemon unchanged, default agent identity unavailable through BlueZ')
        else:
            log('KDE daemon changed during visit')
    with contextlib.closing(dbus.SystemBus(private=True)) as bus:
        if bus.get_name_owner(BLUEZ) != daemon:
            raise ValueError('BlueZ changed, no pairing removed')
        # A disconnect or Release can precede the manager's property update.
        for _ in range(25):
            after = state(bus)
            if after.settings.radio == before.settings.radio:
                break
            time.sleep(.1)
        if not args.dry_run and path and cleanup_allowed(before, after, path):
            adapter = bus.get_object(daemon, before.adapter, introspect=False)
            dbus.Interface(adapter, 'org.bluez.Adapter1').RemoveDevice(dbus.ObjectPath(path), timeout=4)
            log('removed one new test bond')
        for _ in range(25):
            after = state(bus)
            if before.settings == after.settings and after.connected == before.connected:
                break
            time.sleep(.1)
        log(f'after {after!r}')
        if before.settings != after.settings or after.connected != before.connected:
            raise ValueError('State differs, no further device changes attempted')
        log('adapter and all pre-existing paired devices unchanged')
    return 0 if os.waitstatus_to_exitcode(result) == 0 else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('role', choices=KINDS)
    parser.add_argument('--dry-run', action='store_true',
                        help='nonconnectable GATT registration and advertisement for five seconds')
    parser.add_argument('--seconds', type=int, metavar='1..300')
    parser.add_argument('--name-bytes', type=int, choices=(14, 16), default=16,
                        help='14 selects a short ASCII name. 16 keeps the normal role name.')
    parser.add_argument('--early-drops', type=int, choices=range(4), default=0,
                        help='Keep advertising for this many pre-pairing drops of the same peer.')
    args = parser.parse_args()
    if args.seconds is None:
        args.seconds = 240 if args.role == 'sleep' else 90
    if not 1 <= args.seconds <= 300:
        parser.error('duration must be between 1 and 300 seconds')
    if os.geteuid() == 0:
        parser.error('run as the desktop user')
    try:
        with open(__file__, 'rb') as single:
            fcntl.flock(single, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return monitor(args)
    except (dbus.DBusException, ValueError, OSError) as exc:
        log(error_text(exc))
        return 1


if __name__ == '__main__':
    sys.exit(main())
