# SPDX-License-Identifier: GPL-2.0-or-later
"""Processor control and nonblocking I/O observations over a private socket pair."""

from contextlib import contextmanager
from dataclasses import dataclass
import json
import select
import socket
import time


@dataclass(frozen=True)
class CardIO:
    reads: int
    writes: int
    read_bytes: int
    written_bytes: int
    read_errors: int
    write_errors: int
    # QEMU counts elapsed host time around each sector or reliable write.
    # These totals include scheduling delays and use no guest clock scale.
    read_ns: int | None = None
    write_ns: int | None = None

    @classmethod
    def sample(cls, rows):
        for row in rows:
            if row.get("device") == "emmc":
                stats = row["stats"]
                return cls(stats["rd_operations"], stats["wr_operations"],
                           stats["rd_bytes"], stats["wr_bytes"],
                           stats["failed_rd_operations"], stats["failed_wr_operations"],
                           stats.get("rd_total_time_ns"), stats.get("wr_total_time_ns"))
        return None


class Monitor:
    def __init__(self):
        self.channel = None
        self.sequence = 0
        self.buffer = bytearray()
        self.pending = None
        self.poll_at = 0

    @contextmanager
    def opening(self, stack):
        host, guest = socket.socketpair()
        self.channel = stack.enter_context(host)
        stack.callback(self._disconnect)
        with guest:
            host.settimeout(4)
            yield ["-chardev", f"socket,id=board,fd={guest.fileno()}",
                   "-object", "monitor-qmp,id=control,chardev=board"], [guest.fileno()]
        if "QMP" not in self._receive():
            raise RuntimeError("The processor monitor did not start.")
        self.request("qmp_capabilities")
        host.settimeout(1)

    def _disconnect(self):
        self.channel = None
        self.buffer.clear()
        self.pending = None
        self.poll_at = 0

    def _receive(self, *, wait=True):
        while b"\n" not in self.buffer:
            if len(self.buffer) >= 65536:
                raise RuntimeError("Oversized processor reply.")
            if not wait and not select.select([self.channel], [], [], 0)[0]:
                return None
            block = self.channel.recv(65536 - len(self.buffer))
            if not block:
                raise RuntimeError("Incomplete processor reply.")
            self.buffer.extend(block)
        line, _, self.buffer = self.buffer.partition(b"\n")
        response = json.loads(line)
        if not isinstance(response, dict):
            raise RuntimeError("Invalid processor reply.")
        return response

    def _send(self, name, arguments):
        if self.channel is None:
            raise RuntimeError("Wait for the processor to start.")
        self.sequence += 1
        message = {"execute": name, "arguments": arguments, "id": self.sequence}
        self.channel.sendall(json.dumps(message).encode("ascii") + b"\n")
        return self.sequence

    def poll_blocks(self):
        """At most one outstanding sample. Never delay C52 startup for a reply."""
        if self.channel is None:
            return None
        if self.pending is None:
            now = time.monotonic()
            if now < self.poll_at:
                return None
            self.pending = self._send("query-blockstats", {})
            self.poll_at = now + 1
        for _ in range(32):
            reply = self._receive(wait=False)
            if reply is None:
                break
            if reply.get("id") == self.pending:
                self.pending = None
                return reply.get("return")
        return None

    def request(self, name, *, wait_deleted=None, **arguments):
        # A control request can change the media or clock state. Discard any
        # earlier sample by its sequence number and refresh on the next tick.
        self.pending = None
        self.poll_at = 0
        sequence = self._send(name, arguments)
        result = None
        for _ in range(32):
            reply = self._receive()
            if reply.get("id") == sequence:
                if "error" in reply:
                    raise ValueError(f"The emulator declined {name}.")
                result = reply.get("return")
            # A device_del reply alone does not mean the old backend is free.
            if (reply.get("event") == "DEVICE_DELETED"
                    and reply.get("data", {}).get("device") == wait_deleted):
                wait_deleted = None
            if result is not None and wait_deleted is None:
                return result
        raise RuntimeError("Missing processor acknowledgement.")

    def running(self):
        return self.request("query-status")["running"]
