# SPDX-License-Identifier: GPL-2.0-or-later
"""Connect fixed, read-only media to the emulated USB sockets."""

from contextlib import contextmanager
import json
import socket
import time

from . import usb_media

EMPTY, SAMPLE, UPDATE = "empty", "sample", "update"


class Ports:
    """Private socketpair to one emulator process. No listener or guest network."""

    def __init__(self, stack, model, update=None, progress=None):
        self.buses = model.usb_buses
        self.drives = {f"sample{i}": usb_media.sample_drive(stack) for i in range(len(self.buses))}
        self.selected = [EMPTY] * len(self.buses)
        if update is not None:
            self.drives[UPDATE] = usb_media.update_drive(stack, update, model, progress)
            self.selected[0] = UPDATE
        self.control = None
        self.reads = [0] * len(self.buses)
        self.poll_at = 0

    @staticmethod
    def _node(port, choice):
        return f"sample{port}" if choice == SAMPLE else choice

    def _device(self, port, choice):
        return dict(id=f"external{port}", driver="usb-storage", drive=self._node(port, choice),
                    bus=f"usb-bus.{self.buses[port]}", port="1", serial=f"LUMO-USB-{port + 1}")

    @contextmanager
    def opening(self, stack):
        """Install the same USB hardware on cold boot and wake."""
        host, guest = socket.socketpair()
        self.control = stack.enter_context(host)
        stack.callback(self._disconnect)
        with guest:
            host.settimeout(4)
            args = ["-chardev", f"socket,id=ports,fd={guest.fileno()}",
                    "-mon", "chardev=ports,mode=control"]
            fds = [guest.fileno()]
            for name, drive in self.drives.items():
                args += ["-blockdev", f"driver=raw,node-name={name},read-only=on,"
                         f"file.driver=file,file.filename=/proc/self/fd/{drive.fd}"]
                fds.append(drive.fd)
            for i, selected in enumerate(self.selected):
                if selected != EMPTY:
                    device = self._device(i, selected)
                    driver = device.pop("driver")
                    args += ["-device", ",".join([driver, *(f"{k}={v}" for k, v in device.items())])]
            yield args, fds
        self.reader = stack.enter_context(host.makefile("rb"))
        if "QMP" not in self._receive():
            raise RuntimeError("The virtual USB controller did not start.")
        self._request("qmp_capabilities")
        host.settimeout(1)
        self.poll_at = 0
        self.reads[:] = [0] * len(self.buses)

    def _disconnect(self):
        self.control = None

    def _receive(self):
        line = self.reader.readline(65536)
        if not line.endswith(b"\n"):
            raise RuntimeError("Incomplete virtual USB reply.")
        response = json.loads(line)
        if not isinstance(response, dict):
            raise RuntimeError("Invalid virtual USB reply.")
        return response

    def _request(self, name, *, wait_deleted=None, **arguments):
        if self.control is None:
            raise RuntimeError("Wait for the main processor to start.")
        message = {"execute": name, "arguments": arguments}
        self.control.sendall(json.dumps(message).encode("ascii") + b"\n")
        result = None
        for _ in range(32):
            reply = self._receive()
            if "return" in reply:
                result = reply["return"]
            if "error" in reply:
                raise ValueError("The virtual USB controller declined this operation.")
            # device_del acknowledges the request before the old backend
            # is necessarily gone. Wait for that specific device to detach
            # before reusing the socket or the drive on another port.
            if (reply.get("event") == "DEVICE_DELETED"
                    and reply.get("data", {}).get("device") == wait_deleted):
                wait_deleted = None
            if result is not None and wait_deleted is None:
                return result
        raise RuntimeError("Missing virtual USB acknowledgement.")

    def options(self, index):
        choices = {EMPTY: "Disconnected", SAMPLE: "Sample drive"}
        if UPDATE in self.drives and (self.selected[index] == UPDATE or UPDATE not in self.selected):
            choices[UPDATE] = "Firmware update"
        return choices

    def set_port(self, index, choice):
        if (type(index) is not int or not 0 <= index < len(self.buses)
                or choice not in self.options(index)):
            raise ValueError("Select an available USB drive.")
        old = self.selected[index]
        if choice == old:
            return
        if old != EMPTY:
            if self.control:
                name = f"external{index}"
                self._request("device_del", id=name, wait_deleted=name)
            self.selected[index] = EMPTY
            self.reads[index] = 0
        if choice != EMPTY:
            if self.control:
                self._request("device_add", **self._device(index, choice))
            self.selected[index] = choice
        self.poll_at = 0

    def inserted(self):
        """Query actual block backends, independently of the desktop selection."""
        return {row["inserted"]["node-name"] for row in self._request("query-block")
                if row.get("inserted", {}).get("node-name") in self.drives
                and row["inserted"].get("ro")}

    def observe(self):
        if (self.control and any(m != EMPTY for m in self.selected)
                and time.monotonic() >= self.poll_at):
            self.poll_at = time.monotonic() + 1
            counts = {row.get("node-name"): row["stats"]["rd_operations"]
                      for row in self._request("query-blockstats")}
            for index, choice in enumerate(self.selected):
                self.reads[index] = counts.get(self._node(index, choice), 0)
        return tuple(self.reads)
