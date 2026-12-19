# SPDX-License-Identifier: GPL-2.0-or-later
"""Run Lumo TV Emulator locally."""

import argparse
import contextlib
from pathlib import Path
import sys

from .board import Bench
from .machine import CLOCK_DIVISORS, PROGRAMS, Machine


def main():
    parser = argparse.ArgumentParser(description="Lumo TV Emulator for the VIZIO M60-D1")
    parser.add_argument("--card", type=Path, help="Run a disposable copy of a raw or gzip (.gz) M60-D1 card")
    parser.add_argument("--clock-divisor", type=int, choices=CLOCK_DIVISORS, default=1,
                        help="Target host seconds per guest second in card mode (default 1)")
    parser.add_argument("--light", type=int, metavar="COUNT", help="Attach the JSA1130 with a raw count from 0 to 4095")
    args = parser.parse_args()
    if args.clock_divisor != 1 and not args.card:
        parser.error("--clock-divisor requires --card")
    if args.light is not None and not 0 <= args.light <= 4095:
        parser.error("Light level must be between 0 and 4095")
    if args.card and not (PROGRAMS / "SHA256SUMS").is_file():
        parser.error("Build the local CPU engines with 'make engines' first")
    if not args.card and not Bench.library.is_file():
        parser.error("Build the hardware driver with 'make bench' first")
    try:
        from .desktop import application
        from .launcher import Session
    except ImportError as exc:
        parser.error(f"Install PySide6 including WebEngine and WebChannel. {exc}")
    try:
        with contextlib.ExitStack() as lifetime:
            stack = lifetime.enter_context(contextlib.ExitStack())
            board = (Machine(stack, args.card, level=args.light, clock_divisor=args.clock_divisor) if args.card else
                     Bench(stack, level=args.light))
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
