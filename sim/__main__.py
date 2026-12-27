# SPDX-License-Identifier: GPL-2.0-or-later
"""Run Lumo TV Emulator locally.

main() opens the window. sim/command_line.py takes over for `mcp` and
`call` and uses the same options, checks and run() for a session of its own.
"""

import argparse
import contextlib
from pathlib import Path
import sys

from . import access, backends, core_speed, engines, firmware, network, profile
from .machine import CLOCK_DIVISORS


def add_board_options(parser):
    """The options that describe one TV session."""
    parser.add_argument("--model", choices=profile.MODELS, type=str.upper, default=profile.DEFAULT.code,
                        help="Select the board before choosing your firmware")
    parser.add_argument("--update", type=Path, metavar="FILE",
                        help="Attach a UTV or update ZIP to USB 1 with --card")
    parser.add_argument("--clock-divisor", type=int, choices=CLOCK_DIVISORS, default=1,
                        help="Target host seconds per guest second for CPU boots (default 1)")
    parser.add_argument("--cores", choices=core_speed.CHOICES, default="full",
                        help="Run the ARM cores as fast as this computer can (full, the default) or at about the "
                             "TV's speed (tv). The window's Session menu changes it later")
    parser.add_argument("--network", choices=network.NETWORKS, default="offline",
                        help="Give a --card guest internet access through this PC (default offline)")
    parser.add_argument("--light", type=int, metavar="COUNT", help="Attach the JSA1130 with a raw count from 0 to 4095")
    parser.add_argument("--save-folder", type=Path, metavar="DIR",
                        help="Let a connected assistant save new files in this folder, and nowhere else")


def has_board_options(parser, args):
    return any(getattr(args, name) != parser.get_default(name)
               for name in ("model", "update", "clock_divisor", "cores", "network", "light", "save_folder"))


def main():
    if sys.argv[1:2] in (["mcp"], ["call"]):
        from .command_line import main as serve
        return serve(sys.argv[1:])
    parser = argparse.ArgumentParser(description="Lumo TV Emulator", epilog="Use mcp --help to let an AI assistant "
                                     "work in this app and call --help for scripts.")
    boot = parser.add_mutually_exclusive_group()
    boot.add_argument("--firmware", type=Path, nargs="*", metavar="PATH",
                      help="Open the library with up to one card and one update selected")
    boot.add_argument("--card", type=Path, help="Run a disposable copy of a raw, gzip or ZIP card or region folder")
    boot.add_argument("--check-firmware", type=Path, metavar="PATH",
                      help="Identify a card or USB update without booting or saving it")
    boot.add_argument("--demo", action="store_true", help="Boot the interactive CPU and GPU demo without TV firmware")
    add_board_options(parser)
    args = parser.parse_args()
    if args.firmware and len(args.firmware) > 2:
        parser.error("--firmware accepts one card and one update at most")
    if args.check_firmware:
        if args.update:
            parser.error("Use --update with --card. --check-firmware identifies one file.")
        model = profile.resolve(args.model)
        try:
            info = firmware.inspect(args.check_firmware, model)
        except (OSError, ValueError) as exc:
            parser.error(str(exc))
        print(f"{model.title} · {info.description}")
        print("Requires a compatible bootable base card." if info.update else
              "Card layout recognized. Compatibility and full integrity are unverified.")
        return 0
    model, backend, folder = check_board_options(parser, args)

    def prepare(session):
        from PySide6.QtCore import QTimer
        session.access.restore()
        if args.firmware is not None:
            QTimer.singleShot(0, lambda: session.open_card(args.firmware))

    try:
        return run(args, model, backend, folder, prepare)
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"Could not start the emulator. {exc}", file=sys.stderr)
        return 1


def check_board_options(parser, args):
    """The model, its backend and the granted folder. Ends with a usage error if the options do not fit."""
    model = profile.resolve(args.model)
    if args.update and not args.card:
        parser.error("Use --card BASE_IMAGE with --update. The TV needs a compatible bootable card.")
    cpu = args.card or args.demo
    if args.clock_divisor != 1 and not cpu:
        parser.error("--clock-divisor requires --card or --demo")
    if args.cores != "full" and not cpu:
        parser.error("--cores requires --card or --demo")
    if args.network != "offline" and not args.card:
        parser.error("--network requires --card")
    if args.light is not None and not 0 <= args.light <= 4095:
        parser.error("Light level must be between 0 and 4095")
    try:
        backend = backends.for_model(model)
    except ValueError as exc:
        parser.error(str(exc))
    if args.demo and backend.example is None:
        parser.error("No demo is available for the selected model")
    if cpu and not (backend.programs / "SHA256SUMS").is_file():
        parser.error("Booting requires CPU engines. " + engines.setup_hint())
    if not cpu and not backend.bench.library.is_file():
        parser.error("Build the hardware driver with 'make bench' first")
    try:
        folder = access.SaveFolder(args.save_folder) if args.save_folder else None
    except (OSError, ValueError):
        parser.error("--save-folder needs an existing folder.")
    try:
        from . import launcher  # noqa: F401
    except ImportError as exc:
        parser.error(f"Install PySide6 including WebEngine and WebChannel. {exc}")
    return model, backend, folder


def run(args, model, backend, folder, opened):
    """Start one TV in a window and wait until it closes. opened gets the Session first."""
    from .desktop import application
    from .launcher import Session
    with contextlib.ExitStack() as lifetime:
        stack = lifetime.enter_context(contextlib.ExitStack())
        if args.demo:
            board = backend.example(stack, model=model, level=args.light, clock_divisor=args.clock_divisor,
                                    cores=args.cores, programs=backend.programs)
        elif args.card:
            board = backend.guest(stack, args.card, model=model, level=args.light, programs=backend.programs,
                                  clock_divisor=args.clock_divisor, cores=args.cores, update=args.update,
                                  network_mode=args.network)
        else:
            board = backend.bench(stack, model=model, level=args.light)
        app = application()
        session = Session(lifetime, board, save_folder=folder)
        session.window.show()
        opened(session)
        rc = app.exec()
        if session.window.board.error:
            print(session.window.board.error, file=sys.stderr)
            return 1
        return rc


if __name__ == "__main__":
    raise SystemExit(main())
