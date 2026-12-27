# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the stress program demo/sx7_stress.c on the ARM engine and check its report.

Meant for a new QEMU version or a changed patch hardware/sx7-*.patch, and not
part of make check. Clang and LLD build the program in a private folder. It
starts from RAM in the same sandbox as a guest, with an empty card and without
a network. The program compares every result itself and prints what was wrong.
The speed limit of the cores (sim/core_speed.py) can be on, or change many
times a second, which makes the engine drop all translated code each time.
"""

import argparse
import contextlib
import os
from pathlib import Path
import select
import subprocess
import tempfile
import time

from sim import core_speed, engines, isolated, machine, media, process, profile

SOURCES = ("sx7_stress_start.S", "sx7_stress.c")
FLAGS = ("--target=armv7a-none-eabi", "-mcpu=cortex-a9", "-marm", "-mfloat-abi=soft", "-mno-unaligned-access",
         "-O2", "-ffreestanding", "-fno-builtin", "-Wall", "-Wextra", "-Werror", "-Wno-int-to-pointer-cast")
MEMORY = {"sx7ram": process.RAM_MIB, "sx7io": process.BUS_MIB, "sx7video": 1, "sx7lan": 1, "sx7wifi": 1}
CORE = ("results", "skipped", "faults", "traps", "ticks")


def build(rounds, seed):
    """Return the program as an ELF file."""
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as work:
        def tool(*args):
            subprocess.run(args, cwd=work, env=dict(os.environ, LC_ALL="C", TMPDIR=work), check=True, timeout=60)

        for source in SOURCES:
            defines = (f"-DROUNDS={rounds}u", f"-DSEED={seed}u") if source.endswith(".c") else ()
            tool("clang", *FLAGS, *defines, "-c", profile.PROJECT / "demo" / source, "-o", source + ".o")
        tool("ld.lld", "--image-base=0x100000", "-e", "_start", "-o", "stress.elf", *(s + ".o" for s in SOURCES))
        return (Path(work) / "stress.elf").read_bytes()


def run(programs, program, seconds, limit="off"):
    """Start the program. Return everything that it printed, until its last line or the time limit, and the changes
    of the speed limit."""
    with contextlib.ExitStack() as stack:
        args, fds = process.common(), []
        for name, mib in MEMORY.items():
            fds.append(stack.enter_context(media.trial_disk(name, mib * profile.MIB)))
            if name == "sx7video":
                video = fds[-1]
            args += process.shared(name, fds[-1], mib)
        fds.append(stack.enter_context(media.trial_disk("card", machine.CARD_BYTES)))
        args += ["-cpu", "cortex-a9,midr=0x414fc091", "-m", f"{process.RAM_MIB}M", "-smp", "4",
                 "-M", "lumo-sx7-install,memory-backend=sx7ram", "-serial", "stdio",
                 "-drive", f"id=emmc,if=sd,format=raw,file=/proc/self/fd/{fds[-1]}",
                 "-kernel", "/inputs/stress.elf", "-initrd", "/inputs/initrd"]
        # The board accepts a kernel only together with a RAM disk. The program ignores it.
        inputs = {"libfdt.so.1": programs["libfdt.so.1"], "stress.elf": program, "initrd": b"\n"}
        command, copies = stack.enter_context(isolated.sandbox(programs["qemu-system-arm"], inputs, args))
        if limit == "on":
            core_speed.set_limit(video, "tv")
        engine = process.launch_isolated(stack, command, (*fds, *copies))
        text, deadline, changes = b"", time.monotonic() + seconds, 0
        while not text.endswith(b"\n") or text.splitlines()[-1].split()[0] not in (b"DONE", b"STOPPED"):
            left = deadline - time.monotonic()
            ready = select.select([engine.stdout], [], [], max(0, min(left, 0.02) if limit == "flip" else left))[0]
            if limit == "flip" and not ready and left > 0:
                changes += 1
                core_speed.set_limit(video, core_speed.CHOICES[changes % 2])
                continue
            if left <= 0 or not ready:
                text += f"\nNo result after {seconds} seconds\n".encode()
                break
            block = os.read(engine.stdout.fileno(), 65536)
            if not block:
                text += b"\nThe engine ended early\n"
                break
            text += block
        return text.decode("ascii", "replace"), changes


def main():
    parser = argparse.ArgumentParser(prog="python3 -B -m tests.stress_check", description=__doc__.split("\n")[0])
    parser.add_argument("--rounds", type=int, default=1_000_000, help="actions for each of the four cores (%(default)s)")
    parser.add_argument("--seed", type=int, default=1, help="another number gives another order (%(default)s)")
    parser.add_argument("--seconds", type=int, default=600, help="time limit (%(default)s)")
    parser.add_argument("--limit", choices=("off", "on", "flip"), default="off",
                        help="hold the cores to the TV's speed, or change that 50 times a second (%(default)s)")
    options = parser.parse_args()
    start = time.monotonic()
    text, changes = run(engines.load(), build(options.rounds, options.seed), options.seconds, options.limit)
    lines = text.splitlines()
    cores = [dict(zip(CORE, (int(word, 16) for word in line.split()[2:]))) for line in lines if line.startswith("CORE ")]
    if lines[-1] != "DONE 00000000" or len(cores) != 4:
        raise SystemExit("\n".join(["FAIL  ARM engine", *lines]))
    total = {name: sum(core[name] for core in cores) for name in CORE}
    print(f"PASS  ARM engine, four cores with {options.rounds:,} rounds each in {time.monotonic() - start:.0f} s: "
          f"{total['results']:,} results right, {total['skipped']:,} skipped after a change, "
          f"speed limit {options.limit}" + (f" ({changes:,} changes)" if changes else ""))


if __name__ == "__main__":
    main()
