# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional lab-only HEVC decoder and 10-bit UHD plane for open firmware.

The device consumes access units submitted by the guest. It has no URL,
filesystem, server, user account, movie name or sample media input.
"""
from dataclasses import dataclass
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time

from . import isolated, media, process

BASE = 0x0C100000
SLOTS = 8
PLANE_BYTES = 3840 * 2160 * 3
PREVIEW_BYTES = 960 * 540 * 4
SURFACE = 64 + PLANE_BYTES + PREVIEW_BYTES
HEADER = struct.Struct("<6I")


@dataclass(frozen=True)
class Mode:
    image_width: int = 960
    height: int = 540


@dataclass(frozen=True)
class Scanout:
    serial: int
    frame: int
    max_cll: int
    max_fall: int
    peak_nits: int
    black_10000ths: int
    mode = Mode()


def build():
    """Compile on demand in a private directory. Only this model uses libavcodec."""
    source = Path(__file__).resolve().parents[1] / "hardware" / "lab-hevc.c"
    with tempfile.TemporaryDirectory(prefix="lumo-hevc.", dir="/var/tmp") as work:
        output = Path(work) / "lab-hevc"
        try:
            opts = subprocess.check_output(["pkg-config", "--cflags", "--libs", "libavcodec", "libavutil"],
                                           text=True).split()
            subprocess.run(["cc", "-std=c17", "-O3", "-Wall", "-Wextra", str(source), "-o", output, *opts, "-lm"],
                           env={**os.environ, "TMPDIR": work}, check=True, timeout=60)
        except (OSError, subprocess.SubprocessError) as error:
            raise RuntimeError("The UHD lab needs a C compiler, pkg-config and FFmpeg headers") from error
        return output.read_bytes()


class Engine:
    def __init__(self, stack, ram, binary, limit):
        if limit not in (40, 100):
            raise ValueError("Choose the 40 or 100 Mbps test profile")
        self.ram = ram
        self.fd = stack.enter_context(media.ram_file("uhd-plane", SLOTS * SURFACE))
        args, keep = stack.enter_context(isolated.sandbox(binary, {}, [str(ram), str(self.fd), str(limit)]))
        self.proc = process.launch_isolated(stack, args, (*keep, ram, self.fd))
        end = time.monotonic() + 8
        while os.pread(ram, 8, BASE) != struct.pack("<4sI", b"UHD1", limit):
            self.check()
            if time.monotonic() >= end:
                raise RuntimeError("The virtual HEVC decoder did not start")
            time.sleep(0.005)

    def check(self):
        if self.proc.poll() is not None:
            raise RuntimeError("Virtual HEVC decoder stopped")

    def scanout(self, page):
        """Read only a surface explicitly associated with this latched OSD page."""
        if page not in (0, 1):
            raise ValueError("Invalid overlay page")
        location = BASE + 20 + page * 4
        token = os.pread(self.ram, 4, location)
        serial, = struct.unpack("<I", token)
        if not serial:
            return None
        pos = (serial - 1) % SLOTS * SURFACE
        info = Scanout(*HEADER.unpack(os.pread(self.fd, HEADER.size, pos)))
        if info.serial != serial:
            if os.pread(self.ram, 4, location) != token:
                return None
            raise RuntimeError("Missing UHD surface for this page")
        image = os.pread(self.fd, PREVIEW_BYTES, pos + 64 + PLANE_BYTES)
        if os.pread(self.fd, 4, pos) != token or os.pread(self.ram, 4, location) != token:
            return None
        return info, image

    def sample(self, info, x, y):
        """Read an unscaled 10-bit Y, Cb, Cr sample before desktop conversion."""
        if not (0 <= x < 3840 and 0 <= y < 2160):
            raise ValueError("Outside the video plane")
        pos = (info.serial - 1) % SLOTS * SURFACE
        index = (y // 2) * 1920 + x // 2
        offsets = (3840 * y + x, 3840 * 2160 + index, 3840 * 2160 + 1920 * 1080 + index)
        result = tuple(struct.unpack("<H", os.pread(self.fd, 2, pos + 64 + 2 * n))[0] for n in offsets)
        if struct.unpack("<I", os.pread(self.fd, 4, pos))[0] != info.serial:
            raise RuntimeError("UHD surface already recycled")
        return result
