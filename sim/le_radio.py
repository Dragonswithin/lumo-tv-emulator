# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional offline dual-mode controller for Machine(radio=Radio(...)).

Only the existing private sx7wifi memory disk crosses the QEMU boundary.
The ARM guest talks USB HCI. SMP, GATT and HID remain guest responsibilities.
The separate test controller connects exclusively to Bumble's LocalLink.
"""
import asyncio
from collections import deque
from concurrent.futures import Future
from contextlib import AsyncExitStack
import ctypes as ct
import mmap
import threading

from bumble import hci, link

from . import media, profile
from .classic_controller import ClassicController
from .le_accessories import Accessories, DEFAULT, MODELS, NAMES

CLASSIC = ("keyboard", "pad", "headphones")


class _Bus:
    """Use the same acquire/release queues as the emulated USB radio."""

    def __init__(self, mapping):
        self.lib = lib = ct.CDLL(str(profile.PROJECT / "build" / "bench.so"))
        self.base = ct.addressof(ct.c_uint8.from_buffer(mapping))
        self.packet = ct.create_string_buffer(1029)  # HCI_PACKET
        lib.lumo_hci_enable.argtypes = [ct.c_void_p, ct.c_int]
        lib.lumo_hci_enable.restype = None
        lib.lumo_hci_epoch.argtypes = [ct.c_void_p]
        lib.lumo_hci_epoch.restype = ct.c_uint32
        lib.lumo_hci_take.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_void_p]
        lib.lumo_hci_take.restype = ct.c_uint
        lib.lumo_hci_events_read.argtypes = [ct.c_void_p]
        lib.lumo_hci_send.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_char_p, ct.c_uint]

    def epoch(self):
        return self.lib.lumo_hci_epoch(self.base)

    def take(self, epoch):
        size = self.lib.lumo_hci_take(self.base, epoch, self.packet)
        return self.packet[:size]

    def events_read(self):
        return self.lib.lumo_hci_events_read(self.base)

    def send(self, epoch, packet):
        result = self.lib.lumo_hci_send(self.base, epoch, packet, len(packet))
        if result < 0:
            raise ValueError("Unexpected virtual radio packet")
        return bool(result)


class _Controller(ClassicController):
    """One generation of the TV controller. Reset retires its pending replies."""

    def __init__(self, air):
        super().__init__("M60", link=air, public_address="02:57:07:21:05:03")
        self.host = self
        self.events = deque()
        self.acl = deque()
        self.wait_encryption = False
        self.seen = set()
        self.overflow = False

    def on_packet(self, packet):
        # Controller.send_hci_packet schedules this sink on the LocalLink loop.
        # Never echo a controller packet to the command input.
        if packet[:2] == b"\x04\x3e" and packet[3] == 2:
            if not self.le_scan_enable or (packet[5] == 4 and not self.le_scan_type):
                return
            if self.filter_duplicates:
                if packet in self.seen:
                    return
                self.seen.add(packet)
        queue = self.events if packet[0] == 4 else self.acl
        if len(queue) >= 128:
            self.overflow = True
        else:
            queue.append(packet)

    def transfer(self, bus, epoch):
        for _ in range(64):
            packet = bus.take(epoch)
            if not packet:
                break
            if packet[:3] == b"\x01\x0c\x20":
                self.seen.clear()
            super().on_packet(packet)
        if self.overflow:
            raise RuntimeError("Guest stopped reading the virtual Bluetooth controller")
        # Bulk and interrupt endpoints are polled independently. The SMP
        # packets sent after Encryption Change must wait until the USB
        # host has taken that event, including any earlier Command Status.
        if self.wait_encryption:
            if not bus.events_read():
                return
            self.wait_encryption = False
        while self.events and bus.send(epoch, self.events[0]):
            if self.events.popleft()[1] == hci.HCI_ENCRYPTION_CHANGE_EVENT:
                self.wait_encryption = True
                return
        while not self.events and self.acl and bus.send(epoch, self.acl[0]):
            self.acl.popleft()


class Radio:
    """Controls for one offline guest. Only explicitly selected devices advertise."""

    def __init__(self, devices=DEFAULT, *, secure=True, classic=()):
        self.devices = tuple(devices)
        self.classic = tuple(dict.fromkeys(classic))
        if set(self.devices) - set(NAMES) - set(MODELS) or set(self.classic) - set(CLASSIC) or type(secure) is not bool:
            raise ValueError("Unknown virtual accessory or pairing mode")
        self.secure = secure
        self.thread = None

    def start(self, fd):
        media.writable_path(fd, "sx7wifi", profile.MIB)
        if self.thread is not None:
            raise RuntimeError("Radio already started")
        self.ready, self.done = Future(), Future()
        self.thread = threading.Thread(target=self._worker, args=(fd,), name="M60 virtual Bluetooth")
        self.thread.start()
        try:
            self.ready.result(timeout=15)
        except BaseException:
            self.stop()
            raise

    def _worker(self, fd):
        try:
            with mmap.mmap(fd, profile.MIB) as mapping:
                bus = _Bus(mapping)
                bus.lib.lumo_hci_enable(bus.base, 1)
                try:
                    asyncio.run(self._run(bus))
                finally:
                    bus.lib.lumo_hci_enable(bus.base, 0)
        except BaseException as error:
            if not self.ready.done():
                self.ready.set_exception(error)
            self.done.set_exception(error)
        else:
            self.done.set_result(None)

    async def _run(self, bus):
        self.loop = asyncio.get_running_loop()
        self.stopping = asyncio.Event()
        air = link.LocalLink()
        async with AsyncExitStack() as stack:
            self.lab = await Accessories.create(air, stack, secure=self.secure, models=self.devices)
            self.peers = {}
            if self.classic:
                from . import classic_audio, classic_hid
                for name in self.classic:
                    self.peers[name] = (await classic_audio.create(air, stack) if name == "headphones" else
                                        await classic_hid.create(air, stack, name))
            for name in self.devices:
                await self.lab.advertise(name)
            self.ready.set_result(None)
            while not self.stopping.is_set():
                epoch = bus.epoch()
                tv = _Controller(air)
                try:
                    while epoch == bus.epoch() and not self.stopping.is_set():
                        tv.transfer(bus, epoch)
                        await asyncio.sleep(.001)
                finally:
                    tv.stop_inquiry()
                    tv.le_legacy_advertiser.stop()
                    for peer in self.peers.values():
                        for connection in list(peer.device.connections.values()):
                            await connection.disconnect()
                    for name, dev in self.lab.devices.items():
                        if dev.connections:
                            await self.lab.withdraw(name)
                    air.remove_controller(tv)

    def stop(self):
        if self.thread is None:
            return
        if not self.done.done() and hasattr(self, "loop") and not self.loop.is_closed():
            self.loop.call_soon_threadsafe(self.stopping.set)
        self.thread.join()
        self.thread = None
        self.lab = None
        self.peers = {}
        self.done.result()

    def _call(self, action, name, *, classic=False, **kwargs):
        if self.thread is None:
            raise RuntimeError("No running Bluetooth radio")
        if self.done.done():
            self.done.result()
            raise RuntimeError("Bluetooth radio stopped")
        if name not in (self.classic if classic else (*NAMES, *self.devices)):
            raise ValueError("Unknown virtual device")

        async def invoke():
            if classic:
                peer = self.peers[name]
                dev = peer.device
                if action == "send":
                    if name == "headphones":
                        raise ValueError("Headphones have no HID reports")
                    return await peer.send(**kwargs)
                if action == "discoverable":
                    return await dev.set_discoverable(kwargs["enabled"])
                if name == "headphones":
                    return peer.status()
                connection = next(iter(dev.connections.values()), None)
                return dict(name=name, address=str(dev.public_address), connected=bool(connection),
                            encrypted=bool(connection and connection.is_encrypted),
                            bonded=bool(dev.keystore.all_keys), ready=peer.ready)
            if action == "status":
                return self.lab.status(name)
            await getattr(self.lab, action)(name, **kwargs)

        return asyncio.run_coroutine_threadsafe(invoke(), self.loop).result(timeout=5)

    def classic_status(self, name):
        return self._call("status", name, classic=True)

    def classic_input(self, name, **kwargs):
        """Send one complete HIDP input state. No arguments releases every input."""
        self._call("send", name, classic=True, **kwargs)

    def classic_discoverable(self, name, enabled):
        if type(enabled) is not bool:
            raise ValueError("Expected a boolean")
        self._call("discoverable", name, classic=True, enabled=enabled)

    def status(self, name):
        return self._call("status", name)

    def advertise(self, name):
        self._call("advertise", name)

    def withdraw(self, name, *, lost=False):
        self._call("withdraw", name, lost=lost)

    def press(self, name):
        self._call("press", name)

    def release(self, name):
        self._call("release", name)

    def set_battery(self, name, level):
        self._call("set_battery", name, level=level)

    def enter_passkey(self, digits):
        self._call("enter_passkey", "mx-keyboard", digits=digits)

    def xbox_input(self, name="xbox", **fields):
        self._call("xbox_input", name, **fields)
