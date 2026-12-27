# SPDX-License-Identifier: GPL-2.0-or-later
"""Private processes of the virtual TV: the QEMU engines and the standby controller."""
import contextlib
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import time

from . import profile as p
from .media import writable_path

RAM_MIB = 2560
BUS_MIB = 256


class Warnings:
    """The distinct warnings of the engines, with their counts.

    The engines share one pipe for errors and warnings. Nothing else on it is
    kept, and no more than LIMIT different lines are.
    """
    LIMIT, WIDTH = 32, 160
    MARK = b": warning: "

    def __init__(self):
        self.counts = {}
        self.rest = {}

    def feed(self, name, data):
        *lines, rest = (self.rest.get(name, b"") + data).split(b"\n")
        self.rest[name] = rest[-4 * self.WIDTH:]
        for line in lines:
            _, mark, text = line.partition(self.MARK)
            key = name, text[:self.WIDTH].decode("utf-8", "replace").strip()
            if mark and (key in self.counts or len(self.counts) < self.LIMIT):
                self.counts[key] = self.counts.get(key, 0) + 1


def common(*, single_thread=False) -> list[str]:
    """Select a host scheduling mode without changing guest CPU or device counts."""
    return [
        "-L", "/tmp", "-nodefaults", "-no-user-config", "-accel", "tcg,thread=single" if single_thread else "tcg,thread=multi",
        "-display", "none", "-nic", "none", "-monitor", "none", "-no-reboot",
        "-sandbox", "on,obsolete=deny,elevateprivileges=deny,spawn=deny,resourcecontrol=deny",
    ]


def shared(name: str, fd: int, mib: int) -> list[str]:
    """Map a memory file. Linux can only use its 2 MiB pages where the address is aligned like the file."""
    file = writable_path(fd, name, mib * p.MIB)
    return ["-object", f"memory-backend-file,id={name},mem-path={file},size={mib}M,share=on,align=2M"]


def stop(proc: subprocess.Popen):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
    proc.stdout.close()
    proc.stdin.close()


def stop_namespace(handle: int, proc: subprocess.Popen):
    # The PID namespace contains only this simulator. A handle still names the
    # same process after exit, even when the numeric PID has been reused.
    try:
        with contextlib.suppress(ProcessLookupError):
            signal.pidfd_send_signal(handle, signal.SIGKILL)
        # Keep the outer supervisor alive while it collects the namespace.
        # The registered stop() callback handles a stalled supervisor on exit.
        proc.wait(timeout=3)
    finally:
        os.close(handle)


def launch_isolated(stack, cmd: list[str], fds: tuple[int, ...]) -> subprocess.Popen:
    """Wait until the bubblewrap supervisor exists before allowing an immediate simulated power cut."""
    read, write = os.pipe()
    with os.fdopen(read, "rb") as channel:
        with os.fdopen(write, "wb"):
            args = [cmd[0], "--info-fd", str(write), *cmd[1:]]
            proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    pass_fds=(*fds, write), bufsize=0)
            stack.callback(stop, proc)
        deadline = time.monotonic() + 5
        info = bytearray()
        while not info.rstrip().endswith(b"}"):
            if not select.select([read], [], [], max(0.0, deadline - time.monotonic()))[0]:
                raise TimeoutError("Missing simulator process information")
            block = channel.read1(4096 - len(info))
            if not block:
                raise ValueError("Incomplete simulator process information")
            info.extend(block)
        child = json.loads(info)["child-pid"]
        if type(child) is not int or child <= 1:
            raise ValueError("Invalid simulator process")
        handle = os.pidfd_open(child)
        try:
            status = Path(f"/proc/{child}/status").read_text().splitlines()
            if f"PPid:\t{proc.pid}" not in status or "Name:\tbwrap" not in status:
                raise ValueError("Unexpected simulator supervisor")
        except BaseException:
            os.close(handle)
            raise
        stack.callback(stop_namespace, handle, proc)
    return proc
