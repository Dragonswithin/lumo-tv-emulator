# SPDX-License-Identifier: GPL-2.0-or-later
"""Isolate virtual machines from the host and each other."""
import contextlib
import os
from pathlib import Path

from .media import ram_file, seal


@contextlib.contextmanager
def sandbox(program: bytes, files: dict[str, bytes], arguments: list[str], *, executable_input: str | None = None):
    """Pass copies of closed-world inputs by sealed fds. Only a private tmpfs can change."""
    command = [
        "bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
        "--ro-bind", "/usr/lib", "/usr/lib", "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib", "/lib64",
        "--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp", "--chdir", "/tmp",
        "--setenv", "HOME", "/tmp", "--setenv", "LC_ALL", "C", "--setenv", "LD_LIBRARY_PATH", "/inputs",
    ]
    # QEMU creates temporary block overlays here when it opens a sealed image.
    if any("snapshot=on" in arg for arg in arguments):
        command += ["--tmpfs", "/var/tmp"]
    if "simulator" in files:
        raise ValueError("The sandbox program cannot be overridden")
    # User-mode QEMU requires execute permission on the guest ELF too.
    if executable_input is not None and executable_input not in files:
        raise ValueError("Missing executable input")
    descriptors = []
    with contextlib.ExitStack() as stack:
        for name, data in [("simulator", program), *files.items()]:
            if Path(name).name != name or name in ("", "..") or not data:
                raise ValueError("Invalid sandbox input")
            fd = stack.enter_context(ram_file("isolated", len(data)))
            if os.pwrite(fd, data, 0) != len(data):
                raise ValueError("Incomplete sandbox input")
            seal(fd)
            descriptors.append(fd)
            mode = "0500" if name in ("simulator", executable_input) else "0400"
            command += ["--perms", mode, "--ro-bind-data", str(fd), "/inputs/" + name]
        yield command + ["--", "/inputs/simulator", *arguments], tuple(descriptors)
