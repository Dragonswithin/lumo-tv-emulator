# SPDX-License-Identifier: GPL-2.0-or-later
"""Only the fixed outputs of a local CPU build belong to the emulator."""

import hashlib
from pathlib import Path

from . import firmware, profile

PROGRAMS = profile.PROJECT / "build" / "engines" / "programs"
# Order matches the SHA256SUMS lines written by tools/build-engines.sh.
ENGINE_NAMES = ("libfdt.so.1", "libslirp.so.0", "lumo-controller", "lumo-router", "qemu-system-arm",
                "qemu-system-mipsel")
# Shared libraries are installed read-only; every other component is executable.
LIBRARIES = frozenset({"libfdt.so.1", "libslirp.so.0"})
# The programs of older builds, which engine_build recognizes so that make
# engines replaces them. Their standby controller ran in uCsim, and the oldest
# had no network uplink (native/router.c).
LEGACY_NAMES = (
    ("libfdt.so.1", "libslirp.so.0", "lumo-router", "qemu-system-arm", "qemu-system-mipsel", "ucsim_51"),
    ("libfdt.so.1", "qemu-system-arm", "qemu-system-mipsel", "ucsim_51"),
)


def setup_hint():
    preview = (profile.PROJECT / "PREVIEW.sha256").is_file()
    folder = "extracted preview folder" if preview else "source checkout"
    commands = "make fetch\nmake engines" + ("\n./install --with-engines" if preview else "")
    return (f"Check the build requirements in docs/BUILD.md. Open a terminal in the {folder} "
            f"and run these commands.\n\n{commands}\n\nReopen the firmware library when the build finishes.")


def checksums(programs, names=ENGINE_NAMES):
    return "".join(f"{hashlib.sha256(programs[name]).hexdigest()}  {name}\n"
                   for name in names).encode("ascii")


def load(folder=PROGRAMS, names=ENGINE_NAMES):
    """Check the local build and hold the exact verified bytes used by the caller."""
    folder = Path(folder)
    if names == ENGINE_NAMES and not (folder / "lumo-controller").exists() and (folder / "SHA256SUMS").exists():
        raise ValueError("Rebuild the CPU engines with make engines. This build belongs to an older emulator.")
    if any(parent.is_symlink() for parent in (folder, folder.parent, folder.parent.parent)):
        raise ValueError("Use an ordinary directory for the CPU engine build.")
    with firmware.readonly(folder / "SHA256SUMS") as (stream, length):
        if length > 4096:
            raise ValueError("Unexpected CPU build manifest.")
        manifest = stream.read()
    binaries = {}
    for name in names:
        with firmware.readonly(folder / name) as (stream, length):
            if not 0 < length <= 256 * profile.MIB:
                raise ValueError(f"Unexpected size for CPU component {name}.")
            binaries[name] = stream.read()
    if manifest != checksums(binaries, names):
        raise ValueError("Rebuild the CPU engines. The local build checksums do not match.")
    return binaries
