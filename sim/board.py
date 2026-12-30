# SPDX-License-Identifier: GPL-2.0-or-later
"""Board wiring shared by the local test driver and the CPU engines."""

import contextlib
import ctypes as ct
import mmap
import socket
import time

from . import amp, light, media, pcm, profile
from . import sx7a_cables as cables, sx7a_keypad as keys, sx7a_remote as ir, sx7a_signals as signals


class Board:
    """One owner for each page. All descriptors belong to the caller's ExitStack."""

    driver = False
    demo = False
    clock_divisor = 1
    cores = "full"  # speed of the ARM cores, see sim.core_speed
    display = False
    stopping = False
    standby = False
    error = ""
    port = 0
    last_key = ""
    screen_off = False
    main_lost = False
    cover = None
    elapsed_ns = 0

    def __init__(self, stack, connections=None, level=None, *, model=profile.DEFAULT):
        self.model = profile.require_sx7a(model)
        self.stack = stack
        self.bus = self.disk("sx7io", 256)
        self.video = self.disk("sx7video", 1)
        # A cold boot replaces the controller and its shared page together.
        self.controller_group = stack.enter_context(contextlib.ExitStack())
        self.link = self.controller_group.enter_context(media.trial_disk("sx7mcu", profile.MIB))
        self.monitor = signals.Monitor(self.disk(signals.Monitor.NAME, signals.Monitor.MIB))
        self.keypad = keys.Keypad(self.link)
        self.cables = connections if connections is not None else cables.Cables()
        self.cables.publish(self.video)
        self.cables.publish_cec(self.link)
        light.set_light(self.video, level)
        client, server = socket.socketpair(type=socket.SOCK_SEQPACKET)
        self.remote = ir.Remote(stack.enter_context(client))
        self.tx = ir.Transmitter(stack.enter_context(server))
        self.started = time.monotonic_ns()

    def disk(self, label, mib):
        return self.stack.enter_context(media.trial_disk(label, mib * profile.MIB))

    def transmit(self, ns, ready):
        self.keypad.poll()
        if not self.tx.poll(self.link, ns / 1_000_000_000, ready, standby=self.standby):
            raise RuntimeError("Local infrared channel closed")
        self.remote.poll()

    def observe(self):
        sockets = dict(**self.keypad.status(), screen_off=self.screen_off,
                       cables=self.cables.status(self.video, self.bus, self.display, self.link),
                       light=light.light_status(self.video),
                       amplifier=amp.amplifier_controls(self.video))
        status = ""
        if self.driver and not self.standby:
            status = ("" if sockets["cables"].get("active") else "No Signal - ") + f"HDMI-{self.port + 1}"
        data = dict(sockets=sockets, status=status)
        if amplifier := sockets["amplifier"]:
            data["audio"] = dict(level=amp.meter(amplifier["master"]),
                                 muted=bool(amplifier["soft_mute"]))
        return data

    def poll(self):
        # Scaled host time bounds a missing IR reply even if the C52 stalls.
        # Guest key timing and the CPU event history use the C52 itself.
        self.elapsed_ns = (time.monotonic_ns() - self.started) // self.clock_divisor
        self.advance(self.elapsed_ns)
        return self.observe()


COMMANDS = {value: name for name, value in ir.COMMANDS.items()}
BUTTONS = {keys.POWER: "power", keys.INPUT: "input", keys.UP: "volumeup", keys.DOWN: "volumedown"}


class Bench(Board):
    """Host test driver. Only the CPU engines can run an operating system."""

    driver = True
    display = True
    library = profile.PROJECT / "build" / "bench.so"

    def __init__(self, stack, connections=None, level=None, library=None, *, model=profile.DEFAULT):
        if connections is None:
            connections = cables.Cables((signals.DEFAULT,) + cables.EMPTY[1:])
        super().__init__(stack, connections, level, model=model)
        self.lib = lib = ct.CDLL(str(library or self.library))
        lib.bench_new.argtypes = (ct.c_void_p,) * 4
        lib.bench_new.restype = ct.c_void_p
        lib.bench_free.argtypes = (ct.c_void_p,)
        lib.bench_free.restype = None
        lib.bench_tick.argtypes = (ct.c_void_p, ct.c_int64, ct.c_uint, ct.c_uint,
                                   ct.c_uint, ct.POINTER(ct.c_uint32))
        lib.bench_tick.restype = None
        pages = [stack.enter_context(mmap.mmap(fd, 0)) for fd in
                 (self.bus, self.video, self.link, self.monitor.fd)]
        self.handle = lib.bench_new(*(ct.addressof(ct.c_char.from_buffer(page)) for page in pages))
        if not self.handle:
            raise MemoryError("Could not allocate the board driver")
        stack.callback(lib.bench_free, self.handle)
        self.values = (ct.c_uint32 * 4)()
        self.mute = False
        self.master = 0x30
        self.last_ir = self.last_contacts = 0
        self.advance(0)

    def action(self, name):
        self.last_key = name
        if self.standby:
            if name in ir.WAKE_BUTTONS:
                self.standby = self.screen_off = False
            return
        if name == "power":
            self.standby = True
        elif name == "screenoff":
            self.screen_off = not self.screen_off
        elif name == "exit":
            self.screen_off = False
        elif name.startswith("hdmi"):
            self.port = int(name[-1]) - 1
        elif name == "input":
            self.port = (self.port + 1) % 5
        elif name == "mute":
            self.mute = not self.mute
        elif name in ("volumeup", "volumedown"):
            self.master = amp.volume_step(self.master, name == "volumeup")

    def advance(self, ns):
        self.transmit(ns, not self.standby)
        mask = self.keypad.mask
        if mask and not self.last_contacts and mask in BUTTONS:
            self.action(BUTTONS[mask])
        self.last_contacts = mask
        self.lib.bench_tick(self.handle, ns, self.port, self.master, self.mute, self.values)
        request, complete = ir.state(self.link)
        if complete != self.last_ir and request == complete:
            self.last_ir = complete
            code = bytes([complete & 255])
            self.action(COMMANDS.get(code + ir.HOLD if complete >> 31 else code) or COMMANDS[code])

    def observe(self):
        data = super().observe()
        data["tone"] = pcm.observe(data["sockets"]["cables"])
        adc2, adc3, edges, sample = self.values
        sensor = data["sockets"]["light"]
        if not sensor or sensor["measured"] is None:
            sample = 0
        data["test"] = dict(adc=(adc2, adc3), edges=edges,
                            sample=sample & light.LIGHT_MAX if sample & light.LIGHT_PRESENT else None)
        return data
