# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional CPU-backed M60-D1. Local cards are explicit, session-only inputs."""

import contextlib
import fcntl
import gzip
import hashlib
import os
from pathlib import Path
import shutil
import stat
import tempfile
import zlib

from . import light, media, process, profile, sx7_controller as controller
from .board import Board
from .isolated import sandbox
from .sx7b_display import converter_output, graphics_activity, scanout_map

CARD_BYTES = (3_866_624 + 2 * 2_048 + 512) * 1024
COPY_CHUNK = 4 * profile.MIB
CLOCK_DIVISORS = (1, 2, 4, 6, 8, 16)  # hardware/lumo-clock.h
PROGRAMS = profile.PROJECT / "build" / "engines" / "programs"
ENGINE_NAMES = ("libfdt.so.1", "qemu-system-arm", "qemu-system-mipsel", "ucsim_51")


def engines(folder=PROGRAMS):
    """Check the developer's local build for missing, stale or partial copies."""
    manifest = (folder / "SHA256SUMS").read_text("ascii").splitlines()
    binaries = {}
    for name in ENGINE_NAMES:
        data = (folder / name).read_bytes()
        if not data or f"{hashlib.sha256(data).hexdigest()}  {name}" not in manifest:
            raise ValueError(f"Rebuild the CPU engines. Local checksum failed for {name}.")
        binaries[name] = data
    return binaries


def _stream_card(reader, session, progress):
    """Bound even a compressed input to one card. Leave whole empty chunks sparse."""
    zeros = bytes(min(COPY_CHUNK, CARD_BYTES))
    copied = 0
    while copied < CARD_BYTES:
        size = min(CARD_BYTES - copied, COPY_CHUNK)
        block = reader.read(size)
        if len(block) != size:
            raise ValueError("Incomplete virtual card")
        if block == zeros[:size]:
            session.seek(size, os.SEEK_CUR)
        elif session.write(block) != size:
            raise OSError("Incomplete virtual card copy")
        copied += size
        if progress and copied < CARD_BYTES:
            progress(copied, CARD_BYTES)
    if reader.read(1):  # Also forces gzip footer and CRC verification.
        raise ValueError("Virtual card exceeds the supported size")
    session.truncate(CARD_BYTES)


def copy_card(stack, path, *, progress=None):
    """Make an unlinked writable copy on disk. Never pass the input fd to QEMU."""
    message = f"Choose a regular {CARD_BYTES:,}-byte M60-D1 card file or its gzip copy"
    compressed = Path(path).suffix.lower() == ".gz"
    info = os.lstat(path)
    valid_size = info.st_size >= 18 if compressed else info.st_size == CARD_BYTES
    if not stat.S_ISREG(info.st_mode) or not valid_size:
        raise ValueError(message)
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(fd, "rb", buffering=0) as source:
        opened = os.fstat(fd)
        if not os.path.samestat(info, opened) or opened.st_size != info.st_size:
            raise ValueError(message)
        if compressed and (os.pread(fd, 3, 0) != b"\x1f\x8b\x08" or
                           os.pread(fd, 4, opened.st_size - 4) != CARD_BYTES.to_bytes(4, "little")):
            raise ValueError(message)
        if progress:
            progress(0, CARD_BYTES)
        directory = stack.enter_context(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv."))
        session = stack.enter_context(tempfile.TemporaryFile(dir=directory, buffering=0))
        cloned = False
        if not compressed:
            try:
                fcntl.ioctl(session.fileno(), getattr(fcntl, "FICLONE", 0x40049409), fd)
                cloned = True
            except OSError:
                session.truncate(0)
                session.seek(0)
        if not cloned:
            if shutil.disk_usage(directory).free < CARD_BYTES:
                raise OSError("Allow at least 4 GB of free space in /var/tmp")
            try:
                with (gzip.GzipFile(fileobj=source, mode="rb") if compressed
                      else contextlib.nullcontext(source)) as reader:
                    _stream_card(reader, session, progress)
            except (gzip.BadGzipFile, EOFError, zlib.error) as exc:
                raise ValueError("Invalid or incomplete gzip card") from exc
        if progress:
            progress(CARD_BYTES, CARD_BYTES)
        final = os.fstat(fd)
        if (os.fstat(session.fileno()).st_size != CARD_BYTES or final.st_size != opened.st_size
                or final.st_mtime_ns != opened.st_mtime_ns or final.st_ctime_ns != opened.st_ctime_ns):
            raise OSError("The source card changed while being copied")
        session.seek(0)
        return session.fileno()


def uploaded(link):
    released, loaded, *_ = controller.HEADER.unpack(os.pread(link, controller.HEADER.size, 0))
    if not released:
        return None
    if released != 1 or not 0 < loaded <= controller.SLOT:
        raise ValueError("Controller released without a complete program")
    data = os.pread(link, loaded, controller.HEADER.size)
    if len(data) != loaded:
        raise ValueError("Controller code truncated")
    return controller.intel_hex(data)


def read32(fd, offset):
    return int.from_bytes(os.pread(fd, 4, offset), "little")


class Machine(Board):
    """Follow guest releases and the always-on controller's power events."""

    def __init__(self, stack, path, connections=None, level=None, programs=PROGRAMS, *,
                 clock_divisor=1, copy_progress=None):
        if type(clock_divisor) is not int or clock_divisor not in CLOCK_DIVISORS:
            raise ValueError("Unsupported guest clock divisor")
        self.clock_divisor = clock_divisor
        self.programs = engines(Path(programs))
        self.card = copy_card(stack, path, progress=copy_progress)
        super().__init__(stack, connections, level)
        self.ram = self.disk("sx7ram", process.RAM_MIB)
        self.scanout_pages = stack.enter_context(scanout_map(self.ram))
        self.lan = self.disk("sx7lan", 1)
        self.wifi = self.disk("sx7wifi", 1)
        self.tasks = {}
        self.power = controller.power_events(self.link)
        self.cpu = stack.enter_context(contextlib.ExitStack())
        self.start_arm()

    def launch(self, name, binary, arguments, descriptors, rom=None):
        inputs = {"libfdt.so.1": self.programs["libfdt.so.1"]} if rom is None else {"rom.hex": rom}
        scope = self.stack if name == "mcu" else self.cpu
        with sandbox(self.programs[binary], inputs, arguments) as (cmd, fds):
            at = cmd.index("--")
            # All processors, including those relaunched on wake, must share
            # the same time scale. The engines use an unset variable for 1x.
            if self.clock_divisor != 1:
                cmd[at:at] = ["--setenv", "LUMO_SX7A_DIVISOR", str(self.clock_divisor)]
            if name == "mcu":
                cmd[at:at] = ["--setenv", "LUMO_MCU_FD", str(self.link),
                              "--setenv", "LUMO_PANEL_FD", str(self.bus)]
            task = process.launch_isolated(scope, cmd, (*fds, *descriptors))
        os.set_blocking(task.stdout.fileno(), False)
        self.tasks[name] = task

    def start_arm(self):
        args = [
            *process.common(), *process.shared("sx7io", self.bus, process.BUS_MIB),
            "-cpu", "cortex-a9,midr=0x414fc091", "-m", f"{process.RAM_MIB}M", "-smp", "4",
            "-drive", f"if=sd,format=raw,file=/proc/self/fd/{self.card}",
            *process.shared("sx7video", self.video, 1),
            *process.shared(self.monitor.NAME, self.monitor.fd, self.monitor.MIB),
            *process.shared("sx7lan", self.lan, 1), *process.shared("sx7wifi", self.wifi, 1),
            "-device", "sx7-wifi,bus=usb-bus.1,port=1",
            *process.shared("sx7ram", self.ram, process.RAM_MIB),
            *process.shared("sx7mcu", self.link, 1),
            "-M", "lumo-sx7,memory-backend=sx7ram", "-serial", "null", "-serial", "null",
        ]
        self.launch("arm", "qemu-system-arm", args, [self.bus, self.card, self.video, self.monitor.fd,
                                                   self.lan, self.wifi, self.ram, self.link])
        self.standby = False

    def start_media(self):
        for name in ("display", "av"):
            args = [*process.common(single_thread=True), *process.shared("sx7io", self.bus, process.BUS_MIB),
                    *process.shared("sx7ram", self.ram, process.RAM_MIB),
                    "-M", f"lumo-{name},memory-backend=sx7ram", "-m", f"{process.RAM_MIB}M", "-smp", "1"]
            descriptors = [self.bus, self.ram]
            if name == "display":
                args.extend(process.shared("sx7video", self.video, 1))
                descriptors.append(self.video)
            self.launch(name, "qemu-system-mipsel", args, descriptors)
        self.display = True

    def cycle(self):
        events = controller.power_events(self.link)
        if events == self.power:
            return
        if "arm" in self.tasks:
            self.cpu.close()
            for name in ("arm", "display", "av"):
                self.tasks.pop(name, None)
            self.display = False
            self.standby = True
            sensor = light.light_status(self.video)
            for label, fd, size in (("sx7io", self.bus, process.BUS_MIB),
                                    ("sx7ram", self.ram, process.RAM_MIB),
                                    ("sx7video", self.video, 1), ("sx7lan", self.lan, 1),
                                    ("sx7wifi", self.wifi, 1),
                                    (self.monitor.NAME, self.monitor.fd, self.monitor.MIB)):
                media.erase(fd, label, size * profile.MIB)
            self.cables.publish(self.video)
            light.set_light(self.video, sensor["level"] if sensor else None)
        if events[1] != self.power[1]:
            self.start_arm()
        self.power = events

    def observe(self):
        data = super().observe()
        data["graphics"] = graphics_activity(self.video)
        data["watchdog_requests"] = controller.watchdog_requests(self.link)
        return data

    def advance(self, ns):
        self.cycle()
        self.screen_off, self.cover = converter_output(self.video)
        for name, task in self.tasks.items():
            # Drain, discard and bound work per tick. Never retain the guest console.
            for _ in range(16):
                if not task.stdout.read(65536):
                    break
            if task.poll() is not None:
                raise RuntimeError(f"{name} stopped with exit status {task.returncode}")
        if "mcu" not in self.tasks and (rom := uploaded(self.link)):
            args = ["-q", "-b", "-R", "1", "-t", "C52", "-S", "out=/dev/stderr,raw", "/inputs/rom.hex"]
            self.launch("mcu", "ucsim_51", args, [self.link, self.bus], rom)
            if self.tasks["mcu"].stdin.write(b"run\n") != 4:
                raise OSError("Controller failed to start")
        ready = "mcu" in self.tasks and controller.clock_ticks(self.link) > 0
        if ("arm" in self.tasks and "mcu" in self.tasks and not self.display
                and read32(self.bus, 0x094C00D8) == 0xABC00000
                and read32(self.bus, 0x0500EE80) & 0x60 == 0x60):
            self.start_media()
        self.transmit(ns, ready)
