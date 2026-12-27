# SPDX-License-Identifier: GPL-2.0-or-later
"""Build the optional video decoder process and read the frames it shows.

sim/machine.py runs hardware/avd-engine.c beside the two media cores when
it is available. It stands in for all of the chip's video decoders. Without
FFmpeg's development files the board still works, but the stock firmware
finds no decoder and every video stream fails to open. Picture reads the
file that the process fills with the frame that the guest scans out.
sim/desktop.py draws it below the guest's graphics.
"""

import functools
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from . import media, profile

LIBRARIES = ("libavcodec", "libavutil")


def timing_flags():
    """Optional lab rates for hardware/avd-timing.h. The worker inherits no host environment."""
    flags = []
    for name, low, high in (("AVD_BLOCKS_S", 50_000, 10_000_000),
                            ("AVD_BUS_MB_S", 32, 10_000), ("AVD_SHARED_MB_S", 32, 10_000)):
        setting = f"LUMO_{name}"
        value = os.environ.get(setting)
        if value is None:
            continue
        if not (0 < len(value) <= 8 and value.isascii() and value.isdecimal() and low <= int(value) <= high):
            raise ValueError(f"{setting} must be a whole number from {low} to {high}.")
        flags.append(f"-D{name}={int(value)}u")
    return flags


def compile_engine(output, *flags, compiler="cc"):
    """Write one engine binary. The caller owns the directory."""
    source = profile.PROJECT / "hardware" / "avd-engine.c"
    options = subprocess.check_output(["pkg-config", "--cflags", "--libs", *LIBRARIES], text=True,
                                      stderr=subprocess.DEVNULL).split()
    subprocess.run([compiler, "-std=gnu17", "-O2", "-Wall", "-Wextra", *timing_flags(), *flags,
                    str(source), "-o", str(output), *options], env={**os.environ, "TMPDIR": str(Path(output).parent)},
                   check=True, timeout=120)


@functools.cache
def build():
    """Return the engine's bytes, or None without a compiler or FFmpeg headers."""
    with tempfile.TemporaryDirectory(prefix="lumo-tv.", dir="/var/tmp") as work:
        output = Path(work) / "avd-engine"
        try:
            compile_engine(output)
        except (OSError, subprocess.SubprocessError):
            return None
        return output.read_bytes()


class Picture:
    """Reader of the picture file. hardware/avd-present.h defines the layout."""

    NAME = "sx7picture"
    MIB = 69
    HEADER = struct.Struct("<4I")  # sequence, width, height, buffer
    OFFSET = profile.MIB
    BYTES = 34 * profile.MIB
    LIMIT = (4096, 2160)

    def __init__(self, fd):
        media.writable_path(fd, self.NAME, self.MIB * profile.MIB)
        self.fd = fd

    def header(self):
        return self.HEADER.unpack(os.pread(self.fd, self.HEADER.size, 0))

    def read(self, last=None):
        """Return (sequence, width, height, BGRX pixels), or None when nothing changed.

        Zero dimensions mean that the guest shows no decoded frame. The
        writer alternates between two buffers, so a copy is still whole
        if at most one newer frame was published during it.
        """
        sequence, width, height, buffer = self.header()
        if sequence & 1 or sequence == last:
            return None
        if not width or not height or buffer > 1 or width > self.LIMIT[0] or height > self.LIMIT[1]:
            return sequence, 0, 0, b""
        size = width * height * 4
        data = os.pread(self.fd, size, self.OFFSET + buffer * self.BYTES)
        if len(data) != size or (self.header()[0] - sequence) % (1 << 32) > 2:
            return None
        return sequence, width, height, data
