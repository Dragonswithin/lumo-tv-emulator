# SPDX-License-Identifier: GPL-2.0-or-later
"""Connect read-only media and an optional HID receiver to the guest."""

from contextlib import contextmanager
import os
import struct
from typing import NamedTuple

from . import qmp, usb_media

EMPTY, SAMPLE, UPDATE = "empty", "sample", "update"
BOLT = "bolt"

# Host-only USB observation page in lumo-usb.h. The ARM process advertises
# support in the second word. Old engines leave the acknowledgment blank.
REPORT = 0x6800
VERSION = struct.pack("=I", 0x31425355)
SLOT = 128
LAYOUT = struct.Struct("=5Q")
READS = struct.Struct("=II10Q")
EXACT = 1


class ReadStats(NamedTuple):
    operations: int
    bytes_read: int
    errors: int


class Transfers(NamedTuple):
    commands: int
    total: int
    mbr: int
    directory: int
    first: int
    second: int
    first_prefix: int
    second_prefix: int
    unique: tuple[int, int] | None = None


def _slot(index):
    return REPORT + 16 + index * SLOT


def _publish(video, index, drive):
    """Reset counters only with no device in the socket or before launch."""
    region = bytearray(SLOT)
    if drive:
        # The observation page has two slots, regardless of the
        # number of files on the disk. An empty range counts no bytes.
        first, second = (drive.files + ((0, 0), (0, 0)))[:2]
        LAYOUT.pack_into(region, 0, drive.root, *first, *second)
    if os.pwrite(video, region, _slot(index)) != SLOT:
        raise OSError("Could not initialize USB read counters")


def _transfers(video, index):
    offset = _slot(index) + LAYOUT.size
    raw = os.pread(video, READS.size, offset)
    if len(raw) != READS.size:
        return None
    sequence, flags, *counts, first, second = READS.unpack(raw)
    if sequence & 1 or os.pread(video, 4, offset) != raw[:4]:
        return None
    return Transfers(*counts, (first, second) if flags & EXACT else None)


class Ports:
    """Private socketpair to one emulator process. No listener or guest network."""

    def __init__(self, stack, model, update=None, progress=None):
        self.buses = model.usb_buses
        self.drives = {f"sample{i}": usb_media.sample_drive(stack) for i in range(len(self.buses))}
        self.selected = [EMPTY] * len(self.buses)
        if update is not None:
            self.drives[UPDATE] = usb_media.update_drive(stack, update, model, progress)
            self.selected[0] = UPDATE
        self.monitor = qmp.Monitor()
        self.stats = [None] * len(self.buses)
        self.video = None

    def prepare(self, video):
        self.video = video
        if os.pwrite(video, VERSION + bytes(4), REPORT) != 8:
            raise OSError("Could not initialize USB observation page")
        for index, choice in enumerate(self.selected):
            _publish(video, index, self.drives.get(self._node(index, choice)))

    def transfers(self):
        if self.video is None or os.pread(self.video, 4, REPORT + 4) != VERSION:
            return None
        return tuple(_transfers(self.video, i) if choice not in (EMPTY, BOLT) else None
                     for i, choice in enumerate(self.selected))

    @staticmethod
    def _node(port, choice):
        return f"sample{port}" if choice == SAMPLE else choice

    def _device(self, port, choice):
        if choice == BOLT:
            return dict(id=f"external{port}", driver="lumo-bolt", bus="usb-bus.2", port="1")
        return dict(id=f"external{port}", driver="usb-storage", drive=self._node(port, choice),
                    bus=f"usb-bus.{self.buses[port]}", port="1", serial=f"LUMO-USB-{port + 1}")

    @contextmanager
    def opening(self, stack):
        """Install the same USB hardware on cold boot and wake."""
        with self.monitor.opening(stack) as (args, fds):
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
        self.stats[:] = [None] * len(self.buses)

    def options(self, index):
        choices = {EMPTY: "Disconnected", SAMPLE: "Sample drive"}
        if self.selected[index] == BOLT:
            choices[BOLT] = "Virtual Bolt receiver"
        if UPDATE in self.drives and (self.selected[index] == UPDATE or UPDATE not in self.selected):
            choices[UPDATE] = "Firmware update"
        return choices

    def set_port(self, index, choice):
        if (type(index) is not int or not 0 <= index < len(self.buses)
                or (choice not in self.options(index) and not (choice == BOLT and self.buses[index] == 2))):
            raise ValueError("Select an available USB drive.")
        old = self.selected[index]
        if choice == old:
            return
        if old != EMPTY:
            if self.monitor.channel:
                name = f"external{index}"
                self.monitor.request("device_del", id=name, wait_deleted=name)
            self.selected[index] = EMPTY
            self.stats[index] = None
        if choice != EMPTY:
            if self.monitor.channel:
                if self.video is not None:
                    _publish(self.video, index, self.drives.get(self._node(index, choice)))
                self.monitor.request("device_add", **self._device(index, choice))
            self.selected[index] = choice

    def inserted(self):
        """Query actual block backends, independently of the desktop selection."""
        return {row["inserted"]["node-name"] for row in self.monitor.request("query-block")
                if row.get("inserted", {}).get("node-name") in self.drives
                and row["inserted"].get("ro")}

    def observe(self, rows):
        if rows is not None:
            counts = {row.get("node-name"): row["stats"] for row in rows}
            for index, choice in enumerate(self.selected):
                stat = counts.get(self._node(index, choice)) if choice != EMPTY else None
                self.stats[index] = (ReadStats(stat["rd_operations"], stat["rd_bytes"],
                                               stat["failed_rd_operations"]) if stat else None)
        return tuple(s.operations if s else 0 for s in self.stats)
