# SPDX-License-Identifier: GPL-2.0-or-later
"""Private Linux memory disks. No writable block device, shared folder or physical USB drive."""

import contextlib
import ctypes
import fcntl
import os
from collections.abc import Iterator

SEALS = fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_GROW | fcntl.F_SEAL_SEAL


@contextlib.contextmanager
def ram_file(label: str, size: int) -> Iterator[int]:
    fd = os.memfd_create("lumo-" + label, os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING)
    try:
        os.ftruncate(fd, size)
        yield fd
    finally:
        os.close(fd)


def seal(fd: int) -> None:
    fcntl.fcntl(fd, fcntl.F_ADD_SEALS, SEALS)
    if fcntl.fcntl(fd, fcntl.F_GET_SEALS) & SEALS != SEALS:
        raise RuntimeError("Memory disk could not be sealed read-only")


def erase(fd: int, label: str, size: int):
    """Return a dedicated memory file to zeros, as a board's volatile memory after power is removed."""
    writable_path(fd, label, size)
    libc = ctypes.CDLL(None, use_errno=True)
    # FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE. Running simulators that map the file see zeros.
    if libc.fallocate(fd, 3, ctypes.c_longlong(0), ctypes.c_longlong(size)):
        raise OSError(ctypes.get_errno(), "Could not erase the memory file")


def sealed_path(fd: int) -> str:
    if fcntl.fcntl(fd, fcntl.F_GET_SEALS) & SEALS != SEALS:
        raise ValueError("Refusing unsealed media")
    return f"/proc/self/fd/{fd}"


def writable_path(fd: int, label: str, size: int) -> str:
    """Refuse ordinary files and block devices even if the caller supplied a valid descriptor."""
    path = f"/proc/self/fd/{fd}"
    if os.readlink(path) != f"/memfd:lumo-{label} (deleted)" or os.fstat(fd).st_size != size:
        raise ValueError("Expected a dedicated anonymous trial disk")
    limits = fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_GROW
    if fcntl.fcntl(fd, fcntl.F_GET_SEALS) != limits:
        raise ValueError("Expected a fixed-size writable memory file")
    return path


@contextlib.contextmanager
def trial_disk(label: str, size: int) -> Iterator[int]:
    with ram_file(label, size) as fd:
        fcntl.fcntl(fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_GROW)
        yield fd
