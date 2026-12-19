# SPDX-License-Identifier: GPL-2.0-or-later
"""Assemble a disposable guest for an interactive CPU, GPU and input demonstration."""

import os
from pathlib import Path
import subprocess
import tempfile

from . import machine, profile

SOURCES = profile.PROJECT / "demo"


def create_card(work):
    """Keep only .text. The programs run at fixed addresses and need no linker."""
    env = dict(os.environ, LC_ALL="C", TMPDIR=str(work))

    def tool(*args):
        try:
            result = subprocess.run(args, cwd=work, env=env, capture_output=True, check=True, timeout=10)
        except (FileNotFoundError, subprocess.SubprocessError) as exc:
            raise RuntimeError(f"Could not run {args[0]}. The demo needs Clang and LLVM "
                               "with ARM and MIPS support.") from exc
        return result.stdout

    def build(name, target, source, *flags):
        obj = name + ".o"
        tool("clang", f"--target={target}", *flags, "-c", SOURCES / source, "-o", obj)
        if b" R_" in tool("llvm-readelf", "-r", obj):
            raise ValueError(f"Unexpected relocation in {source}")
        tool("llvm-objcopy", "-O", "binary", "-j", ".text", obj, name + ".text")

    build("display", "mipsel-none-elf", "sx7a_boot_media.S", "-DDISPLAY")
    build("audio", "mipsel-none-elf", "sx7a_boot_media.S")
    build("boot", "armv7-none-eabi", "sx7a_boot.S")
    code = (work / "boot.text").read_bytes()
    if not 0 < len(code) <= 12 * 512:
        raise ValueError("Demo program does not fit the reset handoff")
    card = work / "synthetic.raw"
    with card.open("xb") as stream:
        stream.write(code)
        stream.truncate(machine.CARD_BYTES)
    return card


class Demo(machine.Machine):
    """Use the normal card path and release all build files before the first frame."""

    demo = True

    def __init__(self, stack, **options):
        with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as work:
            super().__init__(stack, create_card(Path(work)), **options)
