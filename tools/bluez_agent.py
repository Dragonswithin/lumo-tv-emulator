# SPDX-License-Identifier: GPL-2.0-or-later
"""Temporary agent for one test visit. Its own private BlueZ connection."""
import contextlib
import sys
import termios

import dbus
import dbus.service
from gi.repository import GLib

AGENT = 'org.bluez.Agent1'
MANAGER = 'org.bluez.AgentManager1'
PATH = '/org/lumo/pairing'
HID = '00001812-0000-1000-8000-00805f9b34fb'


class Reject(dbus.DBusException):
    _dbus_error_name = 'org.bluez.Error.Rejected'


class Agent(dbus.service.Object):
    def __init__(self, bus, app):
        self.app = app
        self.prompt = None
        self.live = False
        self.authorized = None
        self.keyboard = app.kind == 'keyboard'
        super().__init__(bus, PATH)
        manager = bus.get_object(app.owner, '/org/bluez', introspect=False)
        self.api = dbus.Interface(manager, MANAGER)

    def start(self):
        path = dbus.ObjectPath(PATH)
        self.capability = 'KeyboardOnly' if self.keyboard else 'NoInputNoOutput'
        self.api.RegisterAgent(path, self.capability, timeout=3)
        self.live = True
        self.api.RequestDefaultAgent(path, timeout=3)

    def close(self):
        self.cancel()
        if self.live:
            self.live = False
            self.api.UnregisterAgent(dbus.ObjectPath(PATH), timeout=3)

    def check(self, sender, device):
        if (sender != self.app.owner or not self.live or self.app.dry
                or self.app.began is None or self.app.kind in ('speaker', 'heart-rate')
                or (self.authorized and self.authorized != str(device))):
            raise Reject()
        try:
            self.app.accept({'device': device}, False)
        except Exception:
            raise Reject() from None
        self.authorized = str(device)

    @dbus.service.method(AGENT, in_signature='o', out_signature='', sender_keyword='sender')
    def RequestAuthorization(self, device, sender=None):
        if self.keyboard:
            raise Reject()
        self.check(sender, device)
        self.app.pairing_notice(str(device))
        if self.app.sleep and self.app.claimed:
            self.app.stop(True, 'new-pairing')
            raise Reject()

    @dbus.service.method(AGENT, in_signature='os', out_signature='', sender_keyword='sender')
    def AuthorizeService(self, device, uuid, sender=None):
        if uuid.lower() != HID:
            raise Reject()
        self.check(sender, device)

    @dbus.service.method(AGENT, in_signature='ou', out_signature='', sender_keyword='sender')
    def RequestConfirmation(self, device, key, sender=None):
        # Never auto-confirm a number comparison.
        raise Reject()

    @dbus.service.method(AGENT, in_signature='o', out_signature='s', sender_keyword='sender')
    def RequestPinCode(self, device, sender=None):
        raise Reject()

    @dbus.service.method(AGENT, in_signature='os', out_signature='', sender_keyword='sender')
    def DisplayPinCode(self, device, code, sender=None):
        raise Reject()

    @dbus.service.method(AGENT, in_signature='ouq', out_signature='', sender_keyword='sender')
    def DisplayPasskey(self, device, code, entered, sender=None):
        raise Reject()

    @dbus.service.method(AGENT, in_signature='o', out_signature='u',
                         async_callbacks=('ok', 'error'), sender_keyword='sender')
    def RequestPasskey(self, device, ok, error, sender=None):
        if not self.keyboard or self.prompt or not sys.stdin.isatty():
            raise Reject()
        self.check(sender, device)
        self.app.pairing_notice(str(device))
        fd = sys.stdin.fileno()
        original = termios.tcgetattr(fd)
        private = list(original)
        private[3] = (private[3] | termios.ICANON) & ~(termios.ECHO | termios.ECHONL)
        termios.tcsetattr(fd, termios.TCSAFLUSH, private)

        def answer(_, condition):
            self.prompt = None
            try:
                if condition & (GLib.IO_HUP | GLib.IO_ERR):
                    raise Reject()
                value = sys.stdin.readline(8)
                if (len(value) != 7 or value[-1] != '\n' or not value.isascii()
                        or not value[:6].isdigit()):
                    raise Reject()
                self.check(sender, device)
                ok(dbus.UInt32(int(value)))
            except Exception:
                error(Reject())
            finally:
                self.restore(fd, original)
            return False

        try:
            sys.stderr.write('Enter the six digits shown by the test TV, then press Return. ')
            sys.stderr.flush()
            watch = GLib.io_add_watch(fd, GLib.PRIORITY_DEFAULT,
                                     GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR, answer)
            self.prompt = (watch, fd, original, error)
        except Exception:
            self.restore(fd, original)
            raise Reject() from None

    @staticmethod
    def restore(fd, saved):
        with contextlib.suppress(termios.error, OSError):
            termios.tcsetattr(fd, termios.TCSAFLUSH, saved)
        print(file=sys.stderr, flush=True)

    def cancel(self):
        if self.prompt:
            watch, fd, saved, error = self.prompt
            self.prompt = None
            GLib.source_remove(watch)
            self.restore(fd, saved)
            error(Reject())

    @dbus.service.method(AGENT, in_signature='', out_signature='', sender_keyword='sender')
    def Cancel(self, sender=None):
        if sender != self.app.owner:
            raise Reject()
        self.cancel()

    @dbus.service.method(AGENT, in_signature='', out_signature='', sender_keyword='sender')
    def Release(self, sender=None):
        if sender != self.app.owner:
            raise Reject()
        self.live = False
        self.cancel()
        self.app.stop(True, 'agent-lost')
