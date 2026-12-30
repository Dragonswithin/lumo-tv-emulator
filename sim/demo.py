# SPDX-License-Identifier: GPL-2.0-or-later
"""Assemble a disposable guest for an interactive CPU, GPU and input demonstration."""

import os
from pathlib import Path
import struct
import subprocess
import tempfile

from . import machine, pcm, profile

SOURCES = profile.PROJECT / "demo"
HANDOFF = 12 * 512
ADDRESS = 0x100000
PAYLOAD = 16 * 1024  # Four SDMA pages in boot0.
COUNTER_SECTOR = 16
COUNTER_OFFSET = sum(size for _, size in profile.M60_D1.regions[:-1]) + 512 * COUNTER_SECTOR
COUNTER = struct.Struct("<8sII")


def create_card(work, *, usb_test=False, mixer_test=False, ethernet_test=False, storage_test=False,
                hci_test=False):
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

    (work / "pcm.table").write_bytes(pcm.table())
    display = ["-DDISPLAY"]
    if mixer_test:
        display.append("-DDEMO_MIXER")
    build("display", "mipsel-none-elf", "sx7a_boot_media.S", *display)
    build("audio", "mipsel-none-elf", "sx7a_boot_media.S")
    address = f"-DDEMO_ADDRESS={ADDRESS}"
    options = ["-DDEMO_USB_READ"] if usb_test or hci_test else []
    if hci_test:
        options.append("-DDEMO_HCI")
    if mixer_test:
        options.append("-DDEMO_MIXER")
    if ethernet_test:
        options.append("-DDEMO_ETHERNET")
    build("boot", "armv7-none-eabi", "sx7a_boot.S", address, *options)
    code = (work / "boot.text").read_bytes()
    if not 0 < len(code) <= PAYLOAD - 4:
        raise ValueError("Demo program does not fit the SDMA transfer")
    # Make an omitted final DMA page distinguishable from zero-filled RAM.
    code = code.ljust(PAYLOAD - 4, b"\0") + b"END!"
    check = sum(word for word, in struct.iter_unpack("<I", code)) & 0xffffffff
    build("loader", "armv7-none-eabi", "sx7a_loader.S", address, f"-DDEMO_STORAGE={int(storage_test)}",
          f"-DDEMO_BYTES={PAYLOAD}", f"-DDEMO_SUM={check}", f"-DDEMO_COUNTER={COUNTER_SECTOR}")
    loader = (work / "loader.text").read_bytes()
    if not 0 < len(loader) <= HANDOFF:
        raise ValueError("Demo loader does not fit the reset handoff")
    card = work / "synthetic.raw"
    with card.open("xb") as stream:
        stream.write(loader)
        stream.seek(HANDOFF)
        stream.write(code)
        stream.seek(COUNTER_OFFSET)
        stream.write(COUNTER.pack(b"LUMOBOOT", 0, 0xffffffff))
        stream.truncate(machine.CARD_BYTES)
    return card


class Demo(machine.Machine):
    """Use the normal card path and release all build files before the first frame."""

    demo = True

    def __init__(self, stack, **options):
        with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as work:
            super().__init__(stack, create_card(Path(work)), **options)

    def observe(self):
        data = super().observe()
        if self.display:
            data["tone"] = pcm.observe(data["sockets"]["cables"], self.ram)
        return data
