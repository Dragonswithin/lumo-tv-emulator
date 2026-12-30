# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional CPU-backed M60-D1. Original card files stay read-only.

The guest's Ethernet and Wi-Fi adapters are always attached. They stay
offline unless the session's network choice starts sim/network.py uplinks.
"""

import contextlib
import fcntl
import gzip
import os
from pathlib import Path
import shutil
import tempfile
import time

from . import (backlight, board_counters, board_monitor, core_speed, decoder, firmware, light, media, network, optical,
               picture_color, process, profile, qmp, readback)
from . import sound_path, sx7_controller as controller, usb
from . import sx7a_latches, sx7a_ledger, sx7a_mixer, sx7a_pman, sx7a_timing as timing, sx7a_window
from .board import Board
from .engines import PROGRAMS, load as engines
from .isolated import sandbox
from .sx7b_display import converter_output, graphics_activity, scanout_map

VIDEO_HEADER, VIDEO_HEADER_BYTES = 0x0E880000, 0x7000  # queue offsets and time stamps, in RAM

CARD_BYTES = profile.DEFAULT.card_bytes
COPY_CHUNK = 4 * profile.MIB
CLOCK_DIVISORS = (1, 2, 4, 6, 8, 16)  # hardware/lumo-clock.h


def check_divisor(divisor):
    if type(divisor) is not int or divisor not in CLOCK_DIVISORS:
        raise ValueError("Unsupported guest clock divisor")


def _stream_card(reader, session, total, progress):
    """Bound even a compressed input to one card. Leave whole empty chunks sparse."""
    zeros = bytes(min(COPY_CHUNK, total))
    copied = 0
    while copied < total:
        size = min(COPY_CHUNK, total - copied)
        block = reader.read(size)
        if len(block) != size:
            raise ValueError("Incomplete virtual card")
        if block == zeros[:size]:
            session.seek(size, os.SEEK_CUR)
        elif session.write(block) != size:
            raise OSError("Incomplete virtual card copy")
        copied += size
        if progress and copied < total:
            progress(copied, total)
    if reader.read(1):  # Also forces footer and CRC verification.
        raise ValueError("Virtual card exceeds the supported size")
    session.truncate(total)


def _clone(destination, source):
    try:
        fcntl.ioctl(destination.fileno(), getattr(fcntl, "FICLONE", 0x40049409), source.fileno())
        return True
    except OSError:
        destination.truncate(0)
        destination.seek(0)
        return False


def copy_card(stack, path, *, model=profile.DEFAULT, progress=None):
    """Make an unlinked writable copy on disk. Never pass the input fd to QEMU."""
    total = model.card_bytes
    with firmware.open_image(path, model) as (info, reader):
        if info.update:
            raise ValueError("A USB update needs a compatible base card. Select a full image to boot.")
        if progress:
            progress(0, total)
        directory = stack.enter_context(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv."))
        session = stack.enter_context(tempfile.TemporaryFile(dir=directory, buffering=0))
        if info.format != "raw" or not _clone(session, reader):
            if shutil.disk_usage(directory).free < total:
                raise OSError(f"Allow at least {total:,} bytes of free space in /var/tmp")
            _stream_card(reader, session, total, progress)
        if progress:
            progress(total, total)
        if os.fstat(session.fileno()).st_size != total:
            raise OSError("Incorrect disposable card size")
        session.seek(0)
        return session.fileno()


def _compress_card(source, dest, total, progress):
    with gzip.GzipFile(filename="", fileobj=dest, mode="wb", compresslevel=1, mtime=0) as packed:
        copied = 0
        while copied < total:
            block = source.read(min(COPY_CHUNK, total - copied))
            if not block:
                raise ValueError("Incomplete virtual card")
            packed.write(block)
            copied += len(block)
            if progress and copied < total:
                progress(copied, total)


def uploaded(link):
    released, loaded, *_ = controller.activity(link)
    if not released:
        return None
    if released != 1 or not 0 < loaded <= controller.SLOT:
        raise ValueError("Controller released without a complete program")
    data = os.pread(link, loaded, controller.HEADER.size)
    if len(data) != loaded:
        raise ValueError("Controller code truncated")
    return data


def read32(fd, offset):
    return int.from_bytes(os.pread(fd, 4, offset), "little")


class Machine(Board):
    """Follow guest releases and the always-on controller's power events."""

    def __init__(self, stack, path, connections=None, level=None, programs=PROGRAMS, *,
                 clock_divisor=1, copy_progress=None, model=profile.DEFAULT,
                 update=None, update_progress=None, network_mode="offline", cores="full", radio=None):
        check_divisor(clock_divisor)
        core_speed.check(cores)
        self.cores = cores
        network.check_mode(network_mode)
        if radio is not None and network_mode != "offline":
            raise ValueError("The virtual Bluetooth radio requires an offline guest.")
        self.radio = radio
        self.profile_readback = os.environ.get("LUMO_READBACK") == "1"
        self.model = profile.require_sx7a(model)
        self.clock_divisor = clock_divisor
        self.programs = engines(Path(programs))
        if (video := decoder.build()):  # optional, see sim/decoder.py
            self.programs["avd-engine"] = video
        self.card = copy_card(stack, path, model=model, progress=copy_progress)
        self.usb = usb.Ports(stack, model, update, update_progress)
        super().__init__(stack, connections, level, model=model)
        self.picture = decoder.Picture(self.disk(decoder.Picture.NAME, decoder.Picture.MIB))
        self.ram = self.disk("sx7ram", process.RAM_MIB)
        self.scanout_pages = stack.enter_context(scanout_map(self.ram))
        self.lan = self.disk("sx7lan", 1)
        self.wifi = self.disk("sx7wifi", 1)
        self.uplinks = network.Uplinks(stack, self.programs, {"ethernet": self.lan, "wifi": self.wifi},
                                       network_mode)
        self.tasks = {}
        self.warnings = process.Warnings()  # since the start of the board
        self.clocks = {"arm": self.usb.monitor, "display": qmp.Monitor(), "av": qmp.Monitor()}
        self.held = None
        self.last_boot = None
        self.power = controller.power_events(self.link)
        self.cpu = stack.enter_context(contextlib.ExitStack())
        core_speed.set_limit(self.video, cores)
        self.start_arm()

    def _require_standby(self):
        # Only the ARM engine can write the card. In standby its entire
        # process group has exited. The C52 never inherits this descriptor.
        if (self.error or not self.standby or set(self.tasks) != {"mcu"}
                or controller.power_events(self.link) != self.power):
            raise ValueError("Wait until the TV is in standby before saving a card.")

    def save_card(self, target, *, progress=None):
        """Publish a separate full eMMC image. Never overwrite any file or link."""
        self._require_standby()
        target = Path(target)
        total = self.model.card_bytes
        suffix = target.suffix.lower()
        if suffix not in (".img", ".raw", ".bin", ".gz"):
            raise ValueError("Use .img for a raw card or .img.gz for a compressed card.")
        if os.path.lexists(target):
            raise FileExistsError("Choose a new filename. Existing files cannot be replaced.")
        if os.fstat(self.card).st_size != total:
            raise ValueError("Incomplete virtual card")
        if progress:
            progress(0, total)
        # A fresh read descriptor leaves the session's file offset alone.
        # Link the completed file only after checking the controller again.
        with (open(f"/proc/self/fd/{self.card}", "rb", buffering=0) as source,
              tempfile.NamedTemporaryFile(prefix=".lumo-card-", dir=target.parent) as dest):
            if suffix == ".gz":
                _compress_card(source, dest, total, progress)
            elif not _clone(dest, source):
                _stream_card(source, dest, total, progress)
            dest.flush()
            os.fsync(dest.fileno())
            if progress:
                progress(total, total)
            self._require_standby()
            os.link(dest.name, target)

    def launch(self, name, binary, arguments, descriptors, rom=None):
        inputs = {"libfdt.so.1": self.programs["libfdt.so.1"]} if rom is None else {"program.bin": rom}
        scope = self.controller_group if name == "mcu" else self.cpu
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

    def start_arm(self, *, cold_link=None):
        self.card_io = None
        if self.profile_readback:
            readback.prepare(self.video)
        link = self.link if cold_link is None else cold_link
        args = [
            *process.common(), *process.shared("sx7io", self.bus, process.BUS_MIB),
            "-cpu", "cortex-a9,midr=0x414fc091", "-m", f"{process.RAM_MIB}M", "-smp", "4",
            "-drive", f"id=emmc,if=sd,format=raw,file=/proc/self/fd/{self.card}",
            *process.shared("sx7video", self.video, 1),
            *process.shared(self.monitor.NAME, self.monitor.fd, self.monitor.MIB),
            *process.shared("sx7lan", self.lan, 1), *process.shared("sx7wifi", self.wifi, 1),
            "-device", "sx7-wifi,bus=usb-bus.1,port=1",
            *process.shared("sx7ram", self.ram, process.RAM_MIB),
            *process.shared("sx7mcu", link, 1),
            "-M", "lumo-sx7,memory-backend=sx7ram", "-serial", "null", "-serial", "null",
        ]
        if cold_link is not None:
            args.append("-S")  # prepare the replacement before executing any guest instruction
        # A TV reads ones here until the AV firmware sets its video input up.
        # What the rest of the memory holds at power-on is not known. It is zero.
        os.pwrite(self.ram, b"\xff" * VIDEO_HEADER_BYTES, VIDEO_HEADER)
        self.usb.prepare(self.video)
        if self.radio is not None:
            # Start before USB enumeration. The CPU stack stops the ARM first,
            # then the radio, before _clear_main erases the shared adapter.
            self.radio.start(self.wifi)
            self.cpu.callback(self.radio.stop)
        with self.usb.opening(self.cpu) as (extra, fds):
            self.launch("arm", "qemu-system-arm", args + extra,
                        [self.bus, self.card, self.video, self.monitor.fd, self.lan, self.wifi, self.ram, link, *fds])
        self.uplinks.start()
        self.standby = False

    def limit_cores(self, choice):
        """Run the ARM cores as fast as the host can, "full", or at about the TV's speed, "tv"."""
        core_speed.set_limit(self.video, choice)
        self.cores = choice

    def start_media(self):
        if "avd-engine" in self.programs:
            shared = [self.ram, self.video, self.picture.fd, self.bus]
            self.launch("decoder", "avd-engine", [str(fd) for fd in shared], shared)
        for name in ("display", "av"):
            args = [*process.common(single_thread=True), *process.shared("sx7io", self.bus, process.BUS_MIB),
                    *process.shared("sx7ram", self.ram, process.RAM_MIB),
                    "-M", f"lumo-{name},memory-backend=sx7ram", "-m", f"{process.RAM_MIB}M", "-smp", "1"]
            descriptors = [self.bus, self.ram, self.video]
            args.extend(process.shared("sx7video", self.video, 1))
            with self.clocks[name].opening(self.cpu) as (extra, fds):
                self.launch(name, "qemu-system-mipsel", args + extra, descriptors + fds)
        self.display = True

    def can_pause(self):
        return (not self.error and self.display and "mcu" in self.tasks and not self.keypad.mask
                and not self.remote.queue and self.remote.ready and not self.held)

    def pause(self):
        if not self.can_pause() or controller.power_events(self.link) != self.power:
            raise ValueError("Wait for startup and any button presses to finish.")
        if not all(monitor.running() for monitor in self.clocks.values()):
            raise ValueError("Wait for all processors to start.")
        try:
            with contextlib.ExitStack() as undo:
                for monitor in self.clocks.values():
                    undo.callback(monitor.request, "cont")
                    monitor.request("stop")
                undo.callback(controller.hold_clock, self.link, False)
                controller.hold_clock(self.link, True)
                if (controller.power_events(self.link) != self.power or
                        any(monitor.running() for monitor in self.clocks.values())):
                    raise ValueError("The board changed state while pausing.")
                self.held = undo.pop_all()
                self.paused_at = time.monotonic_ns()
        except (OSError, RuntimeError, ValueError) as exc:
            # Only a fully restored board may keep running after a refused pause.
            try:
                restored = (not read32(self.link, controller.CLOCK_HELD)
                            and all(monitor.running() for monitor in self.clocks.values()))
            except (OSError, RuntimeError, ValueError):
                restored = False
            if not restored:
                raise RuntimeError("The board could not restore all clocks.") from exc
            raise ValueError("The TV could not pause. All clocks are running.") from exc

    def resume(self):
        if self.held is not None:
            self.held.close()
            self.held = None
            self.started += time.monotonic_ns() - self.paused_at
            if not all(monitor.running() for monitor in self.clocks.values()):
                raise RuntimeError("A processor failed to resume.")

    def can_cold_boot(self):
        return (self.standby and not self.error and set(self.tasks) == {"mcu"}
                and self.remote.standby and not self.remote.queue and not self.keypad.mask)

    def cold_boot(self, *, clock_divisor=None):
        """Restart from the working eMMC, replacing even the always-on C52."""
        previous = self.clock_divisor
        if clock_divisor is None:
            clock_divisor = previous
        check_divisor(clock_divisor)
        self._require_standby()
        if not self.can_cold_boot():
            raise ValueError("Release the TV and remote buttons before a cold boot.")
        with contextlib.ExitStack() as pending:
            try:
                fresh = pending.enter_context(media.trial_disk(controller.LINK, profile.MIB))
            except OSError as exc:
                raise ValueError("Could not allocate a fresh controller.") from exc
            try:
                # No other processor can write the card in standby. Freeze
                # the C52 and recheck power before staging a new ARM.
                controller.hold_clock(self.link, True)
                self._require_standby()
            except (ValueError, OSError, RuntimeError) as exc:
                controller.hold_clock(self.link, False)
                raise ValueError("Could not confirm standby. Wait for the controller to settle.") from exc
            old_io, old_reads = self.card_io, self.usb.stats.copy()
            try:
                media.erase(self.bus, "sx7io", process.BUS_MIB * profile.MIB)
                self.clock_divisor = clock_divisor
                self.start_arm(cold_link=fresh)
                if self.clocks["arm"].running():
                    raise RuntimeError("The new processor started early.")
                self.clocks["arm"].request("cont")
            except (ValueError, OSError, RuntimeError) as exc:
                self.clock_divisor = previous
                self.cpu.close()
                self.tasks.pop("arm", None)
                self.standby = True
                self.card_io = old_io
                self.usb.stats[:] = old_reads
                self._clear_main()
                controller.hold_clock(self.link, False)
                raise ValueError(f"Cold boot failed. The previous controller resumed. {exc}") from exc
            self.controller_group.close()
            self.tasks.pop("mcu")
            self.controller_group.enter_context(pending.pop_all())
            self.link = self.keypad.link = fresh
            self.cables.publish_cec(fresh)
            self.power = (0, 0)
            if clock_divisor != previous:
                # Rebase at the handoff. Applying the new rate to earlier
                # boots would jump the session counter and IR timeouts.
                now = time.monotonic_ns()
                elapsed = (now - self.started) // previous
                self.started = now - elapsed * clock_divisor

    def _clear_main(self):
        self.warnings = process.Warnings()
        self.uplinks.stop()  # before the adapter files are erased
        sensor = light.light_status(self.video)
        for label, fd, size in (("sx7io", self.bus, process.BUS_MIB),
                                ("sx7ram", self.ram, process.RAM_MIB),
                                ("sx7video", self.video, 1), ("sx7lan", self.lan, 1),
                                ("sx7wifi", self.wifi, 1),
                                (self.monitor.NAME, self.monitor.fd, self.monitor.MIB),
                                (self.picture.NAME, self.picture.fd, self.picture.MIB)):
            media.erase(fd, label, size * profile.MIB)
        self.cables.publish(self.video)
        self.monitor.restore_motion()
        light.set_light(self.video, sensor["level"] if sensor else None)
        core_speed.set_limit(self.video, self.cores)

    def cycle(self):
        events = controller.power_events(self.link)
        if events == self.power:
            return
        if "arm" in self.tasks:
            self.cpu.close()
            # The CPU-owned pages are now stable. Read them before the
            # reset, even if a wake also arrived during this poll interval.
            final = self.observe()
            final["power_cut"] = True
            self.last_boot = board_monitor.snapshot(final, self.usb.selected,
                                                    self.elapsed_ns, self.clock_divisor,
                                                    previous_stops=self.power[0])
            for name in ("arm", "display", "av", "decoder"):
                self.tasks.pop(name, None)
            self.display = False
            self.standby = True
            self._clear_main()
            # The C52 keeps running during processor cleanup. A release
            # followed by another stop must leave the board in standby.
            events = controller.power_events(self.link)
        if events[0] == events[1] and events[1] != self.power[1]:
            self.start_arm()
        self.power = events

    def observe(self):
        self.screen_off, self.cover, self.main_lost = converter_output(self.video)
        data = super().observe()
        data["standby"] = self.standby
        data["graphics"] = graphics_activity(self.video)
        data["timing"] = timing.read(self.video, self.bus)
        data["guard"] = sx7a_pman.read(self.video)
        data["uncached"] = sx7a_pman.uncached(self.video)
        if self.profile_readback:
            data["readback"] = readback.read(self.video)
        data["cores"] = core_speed.read(self.video)
        data["ledger"] = sx7a_ledger.read(self.video)
        data["warnings"] = dict(self.warnings.counts)
        data["latches"] = tuple(sx7a_latches.read(self.video, secondary=layer, limit=33)
                                for layer in (False, True))
        data["arm_interrupts"] = board_counters.arm_interrupts(self.video)
        data["media"] = board_counters.media_activity(self.video)
        data["decoder"] = board_counters.decoder_activity(self.video)
        data["optical"] = optical.read(self.video)
        data["sound"] = sound_path.read(self.video)
        data["panel"] = board_counters.panel_activity(self.video, self.link)
        data["backlight"] = backlight.read(self.video)
        data["colors"] = picture_color.read(self.video)
        data["color_format"] = picture_color.color_format(self.video)
        data["panel_power"] = board_counters.panel_power(self.video)
        data["converter_line"] = board_counters.converter_line(self.video)
        data["layer_factor"] = board_counters.layer_factor(self.video)
        data["scaler_unset"] = sx7a_window.unset(self.bus, self.video)
        data["plane_controls"] = sx7a_mixer.controls(self.bus)
        data["gate_activity"] = sx7a_mixer.gate_activity(self.video)
        data["missing_i2c"] = board_counters.missing_starts(self.video)
        rows = self.clocks["arm"].poll_blocks()
        if rows is not None:
            self.card_io = qmp.CardIO.sample(rows)
        data["card_io"] = self.card_io
        data["usb_reads"] = self.usb.observe(rows)
        data["usb_stats"] = tuple(self.usb.stats)
        data["usb_transfers"] = self.usb.transfers()
        data["controller"] = controller.activity(self.link)
        data["front_light"] = controller.front_light(self.link)
        # During cycle() the cached power tuple still describes the
        # previous poll. Capture the actual stop in the last boot report.
        data["power"] = controller.power_events(self.link)
        data["power_trace"] = controller.power_trace(self.link, data["power"])
        data["watchdog_requests"] = controller.watchdog_requests(self.link)
        data["network"] = dict(mode=self.uplinks.mode, links=self.uplinks.status())
        return data

    def advance(self, ns):
        self.cycle()
        for name, task in self.tasks.items():
            # Bound the work per tick. Never retain the guest console, only what the engines warn about.
            for _ in range(16):
                if not (text := task.stdout.read(65536)):
                    break
                self.warnings.feed(name, text)
            if task.poll() is not None:
                raise RuntimeError(f"{name} stopped with exit status {task.returncode}")
        if "mcu" not in self.tasks and (rom := uploaded(self.link)):
            self.launch("mcu", "lumo-controller", ["/inputs/program.bin"], [self.link, self.bus], rom)
        ready = "mcu" in self.tasks and controller.clock_ticks(self.link) > 0
        if ("arm" in self.tasks and "mcu" in self.tasks and not self.display
                and read32(self.bus, 0x094C00D8) == 0xABC00000
                and read32(self.bus, 0x0500EE80) & 0x60 == 0x60):
            self.start_media()
        self.transmit(ns, ready)
