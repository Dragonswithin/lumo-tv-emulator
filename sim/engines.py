# SPDX-License-Identifier: GPL-2.0-or-later
"""Only the fixed outputs of a local CPU build belong to the emulator."""

import hashlib
from pathlib import Path

from . import firmware, profile

PROGRAMS = profile.PROJECT / "build" / "engines" / "programs"
ENGINE_NAMES = ("libfdt.so.1", "qemu-system-arm", "qemu-system-mipsel", "ucsim_51")


def setup_hint():
    if (profile.PROJECT / "PREVIEW.sha256").is_file():
        return ("In the extracted preview, run make fetch, make engines and "
                "./install --with-engines. Then reopen the app.")
    return "Run make fetch and make engines in the source checkout. Then reopen the app."


def checksums(programs):
    return "".join(f"{hashlib.sha256(programs[name]).hexdigest()}  {name}\n"
                   for name in ENGINE_NAMES).encode("ascii")


def load(folder=PROGRAMS):
    """Check the local build and hold the exact verified bytes used by the caller."""
    folder = Path(folder)
    if any(parent.is_symlink() for parent in (folder, folder.parent, folder.parent.parent)):
        raise ValueError("Use an ordinary directory for the CPU engine build.")
    with firmware.readonly(folder / "SHA256SUMS") as (stream, length):
        if length > 4096:
            raise ValueError("Unexpected CPU build manifest.")
        manifest = stream.read()
    binaries = {}
    for name in ENGINE_NAMES:
        with firmware.readonly(folder / name) as (stream, length):
            if not 0 < length <= 256 * profile.MIB:
                raise ValueError(f"Unexpected size for CPU component {name}.")
            binaries[name] = stream.read()
    if manifest != checksums(binaries):
        raise ValueError("Rebuild the CPU engines. The local build checksums do not match.")
    return binaries
