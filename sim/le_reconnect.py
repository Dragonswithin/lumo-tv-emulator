# SPDX-License-Identifier: GPL-2.0-or-later
"""A test central and an independent check of LE reconnects on the offline lab.

The existing bond belongs to the host. Only an explicit forget removes it.
Three attempts per rolling minute is a test assumption. Clocks return seconds.
"""
import asyncio
from collections import deque
import time

from bumble import core, hci, keys
from bumble.snoop import Snooper


LIMIT = 3
REJECTED = "This controller forgot the TV, so choose Remove and pair again"


class Host:
    """One simulated central's reconnect policy for one static LE peer."""

    def __init__(self, tv, address, show, *, clock=time.monotonic):
        if not isinstance(tv.keystore, keys.MemoryKeyStore):
            raise ValueError("Expected the test central's memory-only bond store")
        self.tv, self.address, self.show = tv, address, show
        self.clock = clock
        self.recent = deque(maxlen=LIMIT)
        self.blocked = False
        self.lock = asyncio.Lock()

    async def bonded(self):
        return await self.tv.keystore.get(str(self.address)) is not None

    async def forget(self):
        """The simulated guest explicitly chose to remove this peer."""
        async with self.lock:
            await self.tv.keystore.delete(str(self.address))
            await self.tv.refresh_resolving_list()
            self.blocked = False

    async def reconnect(self):
        """Make at most one attempt. Return an encrypted link or None."""
        async with self.lock, asyncio.timeout(5):
            if self.blocked or not await self.bonded():
                return None
            live = self.tv.find_connection_by_bd_addr(self.address, core.PhysicalTransport.LE)
            if live is not None:
                return live if live.is_encrypted else None
            now = self.clock()
            if len(self.recent) == LIMIT and now - self.recent[0] < 60:
                return None
            self.recent.append(now)
            connection = await self.tv.connect_le(self.address)
            try:
                await connection.encrypt()
                return connection if connection.is_encrypted else None
            except hci.HCI_Error as error:
                if error.error_code != hci.HCI_PIN_OR_KEY_MISSING_ERROR:
                    raise
                self.blocked = True
                self.show(REJECTED)
                return None
            finally:
                if not connection.is_encrypted and self.tv.lookup_connection(connection.handle) is connection:
                    await connection.disconnect()
                    # LocalLink delivers the peripheral's completion a turn later.
                    await asyncio.sleep(0)


class Audit:
    """For one guest peer, feed actual outgoing attempts and missing-bond events."""

    def __init__(self, *, clock=time.monotonic):
        self.clock = clock
        self.recent = deque()
        self.attempts = self.peak = self.rejections = 0
        self.retried = False

    def attempt(self):
        now = self.clock()
        if self.recent and now < self.recent[-1]:
            raise ValueError("Expected a monotonic clock")
        while self.recent and self.recent[0] <= now - 60:
            self.recent.popleft()
        self.recent.append(now)
        self.attempts += 1
        self.peak = max(self.peak, len(self.recent))
        if self.rejections:
            self.retried = True

    def reject(self):
        self.rejections += 1

    def check_limit(self):
        if self.peak > LIMIT:
            raise AssertionError(f"{self.peak} reconnect attempts in a minute (limit {LIMIT})")

    def check_rejection(self, notices, *, bonded):
        self.check_limit()
        if self.retried or self.rejections > 1:
            raise AssertionError("Guest retried a rejected bond")
        if not self.attempts or self.rejections != 1:
            raise AssertionError("No rejected reconnect observed")
        if not bonded:
            raise AssertionError("Guest removed the bond without an explicit forget")
        if (len(notices) != 1 or len(notices[0].splitlines()) != 1 or
                not notices[0].endswith("Remove and pair again")):
            raise AssertionError("Expected one notice ending in 'Remove and pair again'")
        return True


class Observer(Snooper):
    """Observe a Bumble guest independently of Host. Keep no packets or keys."""

    def __init__(self, tv, address, *, clock=time.monotonic):
        self.tv, self.address = tv, address
        self.audit = Audit(clock=clock)

    def __enter__(self):
        if self.tv.host.snooper is not None:
            raise ValueError("Another observer is active on the test host")
        self.tv.host.snooper = self
        self.tv.host.on("connection_encryption_failure", self._failed)
        return self

    def __exit__(self, *_):
        self.tv.host.remove_listener("connection_encryption_failure", self._failed)
        self.tv.host.snooper = None

    def snoop(self, packet, direction):
        # Count even a connect command that never reaches connection complete.
        # Only parse LE Create Connection (legacy or extended).
        if direction == self.Direction.HOST_TO_CONTROLLER and packet[:3] in (b"\x01\x0d\x20", b"\x01\x43\x20"):
            request = hci.HCI_Packet.from_bytes(packet)
            if not request.initiator_filter_policy and request.peer_address == self.address:
                self.audit.attempt()

    def _failed(self, handle, status):
        conn = self.tv.lookup_connection(handle)
        if (status == hci.HCI_PIN_OR_KEY_MISSING_ERROR and conn and
                conn.transport == core.PhysicalTransport.LE and conn.peer_address == self.address):
            self.audit.reject()

    @property
    def attempts(self):
        return self.audit.attempts

    @property
    def peak(self):
        return self.audit.peak

    async def check_rejection(self, notices):
        bonded = await self.tv.keystore.get(str(self.address)) is not None
        return self.audit.check_rejection(notices, bonded=bonded)
