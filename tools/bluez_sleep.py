# SPDX-License-Identifier: GPL-2.0-or-later
"""Reconnect one already claimed mouse. Keep the visit and GATT service alive."""
import time


class SleepRounds:
    delays = (5, 5, 45)
    limit = 6
    # Ten pixels out and back, no buttons, wheel or keyboard.
    burst = (b'\0\1\0\0',) * 10 + (b'\0\xff\0\0',) * 10

    def __init__(self, app, log):
        self.app, self.log = app, log
        self.phase = 'pair'
        self.identity = None
        self.planned = self.number = self.count = 0
        self.changed_at = 0
        self.ad_at = self.connected = self.subscribed = self.first = None
        self.logged = True

    def check(self, current):
        a, before = self.app, self.app.before
        if current.connected - {a.peer} or current.devices.keys() - before.devices.keys() - {a.peer}:
            return a.stop(True, 'foreign')
        if (before.adapter != current.adapter
                or any(current.devices.get(p) != d for p, d in before.devices.items())
                or any(current.settings.paired.get(p) != d
                       for p, d in before.settings.paired.items())):
            return a.stop(True, 'state-changed')
        peer = current.devices.get(a.peer, {})
        if (not peer.get('Paired') or not peer.get('Bonded')
                or current.paired != before.paired | {a.peer}):
            return a.stop(True, 'bond-lost')
        if (not self.identity or peer.get('Address') != self.identity
                or peer.get('Trusted') is not False or peer.get('Blocked', False)):
            return a.stop(True, 'identity-changed')
        return True

    def identify(self, current):
        a = self.app
        self.identity = current.devices[a.peer].get('Address')
        if not self.check(current):
            return False
        if any(d.get('Address', '').casefold() in ('', self.identity.casefold())
               for d in a.before.devices.values()):
            return a.stop(True, 'foreign')
        self.changed_at = time.monotonic()
        self.phase = 'awake'
        return True

    def finish(self, reason):
        if self.logged:
            return
        self.logged = True

        def ms(stamp):
            if stamp is None or self.ad_at is None:
                return '-'
            return f'{(stamp - self.ad_at) * 1000:.1f}'

        self.log(f'round={self.number} source={self.source} silence_s={self.delay} '
                 f'connected_ms={ms(self.connected)} subscribed_ms={ms(self.subscribed)} '
                 f'first_ms={ms(self.first)} sent={self.count} result={reason}')

    def subscription(self, stamp):
        if self.phase in ('awake', 'listening') and self.first is None:
            self.subscribed = stamp

    def link(self, up, now):
        """The signal provides timing. Only a checked snapshot enables input."""
        a = self.app
        if a.reason:
            return
        if self.ad_at is not None and self.first is None and now >= self.ad_at + 20:
            return a.stop(True, 'return-timeout')
        if up:
            if self.phase in ('quiet', 'registering'):
                return a.stop(True, 'early-return')
            if self.phase == 'listening':
                self.connected = self.changed_at = now
                self.phase = 'awake'
                a.withdraw()
            return
        if self.phase in ('quiet', 'registering', 'listening'):
            return
        own = self.phase == 'disconnect'
        self.finish('ok' if self.count == len(self.burst) else 'interrupted')
        if self.number >= self.limit:
            return a.stop(True, 'round-limit')
        self.source = 'mouse' if own else 'tv'
        self.delay = self.delays[self.planned] if own else 5
        self.planned += int(own)
        self.number += 1
        self.logged = False
        self.count = 0
        self.phase, self.changed_at = 'quiet', now
        a.next_report = now  # Cancel the drain timer or standby window.
        self.connected = self.ad_at = self.first = self.subscribed = None
        a.suspended = False
        for val in [*a.reports.values(), a.battery]:
            val.subscribed = False
        a.reports[1].value = a.layout.neutral[1]
        a.withdraw()

    def advertised(self):
        a = self.app
        a.on_air = True
        if a.reason or self.phase != 'registering':
            return a.withdraw()
        self.ad_at = self.changed_at = time.monotonic()
        self.phase = 'listening'

    def advance(self, current, checked_at, now):
        a = self.app
        if a.reason:
            return False
        if now >= a.began + a.seconds:
            return a.stop(True, 'deadline')
        if self.ad_at is not None and self.first is None and now >= self.ad_at + 20:
            return a.stop(True, 'return-timeout')
        if checked_at < self.changed_at:  # A reply from before the latest link edge.
            return True
        if not a.claimed:
            if (len(current.connected) > 1 or current.connected & a.before.devices.keys()
                    or (a.peer and current.connected - {a.peer})):
                return a.stop(True, 'foreign')
            if any(current.devices.get(p) != d for p, d in a.before.devices.items()):
                return a.stop(True, 'state-changed')
            if current.connected:
                a.claim(next(iter(current.connected)))
            elif a.peer:
                return a.stop(True, 'link-gone')
            return True
        if not self.check(current):
            return False
        if not current.connected:
            self.link(False, now)
            if (self.phase == 'quiet' and now >= self.changed_at + self.delay
                    and not a.reason):
                self.phase = 'registering'
                a.advertise(self.advertised, max(1, int(a.began + a.seconds - now)))
            return not a.reason
        self.link(True, now)
        if a.reason:
            return False
        if self.phase == 'disconnect':
            if now - self.changed_at >= 6:
                return a.stop(True, 'disconnect-timeout')
            return True
        if now < a.next_report:
            return True
        if self.count == len(self.burst):
            # Let the final notification leave BlueZ before ending the link.
            self.finish('ok')
            if self.number == self.limit:
                return a.stop(reason='complete')
            if self.planned == len(self.delays):
                if self.source == 'mouse' and self.phase != 'standby':
                    self.phase = 'standby'
                    a.next_report = min(now + 30, a.began + a.seconds - .25)
                    self.log('standby window open for up to 30s, no reports')
                    return True
                return a.stop(reason='complete')
            self.phase, self.changed_at = 'disconnect', now
            return a.disconnect(current)
        if (a.suspended or not a.reports[1].subscribed
                or (self.number and self.subscribed is None)):
            return True
        if a.reports[1].send(self.burst[self.count]):
            if self.count == 0:
                self.first = time.monotonic()
            self.count += 1
            a.sent += 1
            a.next_report = now + (1 if self.count == len(self.burst) else .04)
        return True
