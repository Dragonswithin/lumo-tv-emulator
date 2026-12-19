# SPDX-License-Identifier: GPL-2.0-or-later
"""Synchronous control of one local QEMU process using a private socket pair."""

from contextlib import contextmanager
import json
import socket


class Monitor:
    def __init__(self):
        self.channel = None
        self.sequence = 0

    @contextmanager
    def opening(self, stack):
        host, guest = socket.socketpair()
        self.channel = stack.enter_context(host)
        stack.callback(self._disconnect)
        with guest:
            host.settimeout(4)
            yield ["-chardev", f"socket,id=board,fd={guest.fileno()}",
                   "-mon", "chardev=board,mode=control"], [guest.fileno()]
        self.reader = stack.enter_context(host.makefile("rb"))
        if "QMP" not in self._receive():
            raise RuntimeError("The processor monitor did not start.")
        self.request("qmp_capabilities")
        host.settimeout(1)

    def _disconnect(self):
        self.channel = None

    def _receive(self):
        line = self.reader.readline(65536)
        if not line.endswith(b"\n"):
            raise RuntimeError("Incomplete processor reply.")
        response = json.loads(line)
        if not isinstance(response, dict):
            raise RuntimeError("Invalid processor reply.")
        return response

    def request(self, name, *, wait_deleted=None, **arguments):
        if self.channel is None:
            raise RuntimeError("Wait for the processor to start.")
        self.sequence += 1
        message = {"execute": name, "arguments": arguments, "id": self.sequence}
        self.channel.sendall(json.dumps(message).encode("ascii") + b"\n")
        result = None
        for _ in range(32):
            reply = self._receive()
            if reply.get("id") == self.sequence:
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
