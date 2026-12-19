# SPDX-License-Identifier: GPL-2.0-or-later
"""Run Lumo TV Emulator locally."""

import argparse
import contextlib
from pathlib import Path
import sys

from . import firmware, profile
from .board import Bench
from .demo import Demo
from .machine import CLOCK_DIVISORS, PROGRAMS, Machine


def main():
    parser = argparse.ArgumentParser(description="Lumo TV Emulator")
    parser.add_argument("--model", choices=profile.MODELS, type=str.upper, default=profile.DEFAULT.code,
                        help="Select the board before choosing your firmware")
    boot = parser.add_mutually_exclusive_group()
    boot.add_argument("--card", type=Path, help="Run a disposable copy of a raw, gzip or ZIP card")
    boot.add_argument("--check-firmware", type=Path, metavar="FILE",
                      help="Identify a card or USB update without booting or saving it")
    boot.add_argument("--demo", action="store_true", help="Boot the interactive CPU and GPU demo without TV firmware")
    parser.add_argument("--update", type=Path, metavar="FILE",
                        help="Attach a UTV or update ZIP to USB 1 with --card")
    parser.add_argument("--clock-divisor", type=int, choices=CLOCK_DIVISORS, default=1,
                        help="Target host seconds per guest second for CPU boots (default 1)")
    parser.add_argument("--light", type=int, metavar="COUNT", help="Attach the JSA1130 with a raw count from 0 to 4095")
    args = parser.parse_args()
    model = profile.resolve(args.model)
    if args.update and not args.card:
        parser.error("Use --card BASE_IMAGE with --update. The TV needs a compatible bootable card.")
    if args.check_firmware:
        try:
            info = firmware.inspect(args.check_firmware, model)
        except (OSError, ValueError) as exc:
            parser.error(str(exc))
        print(f"{model.title} · {info.description}")
        print("Requires a compatible bootable base card." if info.update else
              "Card layout recognized. Compatibility and full integrity are unverified.")
        return 0
    cpu = args.card or args.demo
    if args.clock_divisor != 1 and not cpu:
        parser.error("--clock-divisor requires --card or --demo")
    if args.light is not None and not 0 <= args.light <= 4095:
        parser.error("Light level must be between 0 and 4095")
    if cpu and not (PROGRAMS / "SHA256SUMS").is_file():
        parser.error("Build the local CPU engines with 'make engines' first")
    if not cpu and not Bench.library.is_file():
        parser.error("Build the hardware driver with 'make bench' first")
    try:
        from .desktop import application
        from .launcher import Session
    except ImportError as exc:
        parser.error(f"Install PySide6 including WebEngine and WebChannel. {exc}")
    try:
        with contextlib.ExitStack() as lifetime:
            stack = lifetime.enter_context(contextlib.ExitStack())
            if args.demo:
                board = Demo(stack, model=model, level=args.light, clock_divisor=args.clock_divisor)
            elif args.card:
                board = Machine(stack, args.card, model=model, level=args.light,
                                clock_divisor=args.clock_divisor, update=args.update)
            else:
                board = Bench(stack, model=model, level=args.light)
            app = application()
            session = Session(lifetime, board)
            session.window.show()
            rc = app.exec()
            if session.window.board.error:
                print(session.window.board.error, file=sys.stderr)
                return 1
            return rc
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"Could not start the emulator. {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
