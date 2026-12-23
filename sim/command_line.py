# SPDX-License-Identifier: GPL-2.0-or-later
"""`lumo-tv-emulator mcp` for assistants and `lumo-tv-emulator call` for scripts.

Both use the commands of sim/commands.py. Alone, they join the open window
whose user allows AI access and never start a TV or load Qt. With --bench,
--demo or --card, `mcp` runs a session of its own instead. That is the
normal window of sim/launcher.py on Qt's offscreen platform. The protocol
then runs in a second thread, connected by a private socket pair, so Qt and
the board keep the main thread. Such a session ends with its client, also
when that sends SIGTERM, and removes its working card like a closed window.
"""

import argparse
import base64
import json
import os
from pathlib import Path
import select
import signal
import socket
import sys
import threading

from . import __main__ as launch
from . import access, commands, mcp_server
from .commands import CommandError

# The same settings as in the Makefile's check-offscreen, so no window can open.
OFFSCREEN = {"QT_QPA_PLATFORM": "offscreen", "QT_QUICK_BACKEND": "software", "LIBGL_ALWAYS_SOFTWARE": "1",
             "QTWEBENGINE_CHROMIUM_FLAGS": "--disable-gpu --mute-audio"}


def parser():
    top = argparse.ArgumentParser(prog="lumo-tv-emulator", description="Let an assistant or a script use the emulator")
    choices = top.add_subparsers(dest="mode", required=True)
    mcp = choices.add_parser("mcp", help="serve an AI assistant on standard input and output",
                             description="Serve an AI assistant over MCP. The assistant's client starts and stops this "
                                         "command. Without --bench, --demo or --card it joins the open window that "
                                         "allows AI access.")
    mcp.add_argument("--read-only", action="store_true", help="Offer only the tools that change nothing")
    where = mcp.add_mutually_exclusive_group()
    where.add_argument("--window", type=int, metavar="PID", help="Join only the window with this process ID")
    where.add_argument("--bench", action="store_true", help="Run a hardware bench without a window")
    where.add_argument("--demo", action="store_true", help="Run the CPU demo without a window")
    where.add_argument("--card", type=Path, help="Run a disposable copy of this card without a window")
    launch.add_board_options(mcp)
    call = choices.add_parser("call", help="run one command in the open window",
                              description="Run one command in the open window that allows AI access and print its "
                                          "answer as JSON. Without a name, list the commands.")
    call.add_argument("--window", type=int, metavar="PID", help="Use only the window with this process ID")
    call.add_argument("--output", type=Path, metavar="FILE", help="Write the picture of emulator_capture to a new file")
    call.add_argument("name", nargs="?", help="Command, such as emulator_status")
    call.add_argument("input", nargs="?", default="{}", help="Its input as a JSON object")
    return top, mcp


def main(arguments):
    top, mcp = parser()
    args = top.parse_args(arguments)
    if args.mode == "call":
        if args.output and args.name != "emulator_capture":
            top.error("--output keeps the picture of emulator_capture.")
        return call(args)
    if args.bench or args.demo or args.card:
        return own_session(mcp, args)
    if launch.has_board_options(mcp, args):
        mcp.error("Options for a TV need --bench, --demo or --card. An open window keeps its own.")
    link = access.Link("An assistant", window=args.window)
    try:
        mcp_server.Server(link, mcp_server.reserve_output(), read_only=args.read_only).run(0)
    except KeyboardInterrupt:
        return 130
    return 0


def leave(*_):
    """End the session from a signal. An exception could not cross Qt's event loop."""
    from PySide6.QtCore import QCoreApplication
    if app := QCoreApplication.instance():
        app.quit()
    else:
        raise SystemExit(0)


def own_session(options, args):
    """Run a TV for this client alone. The protocol starts first, because a card can take a while to copy."""
    model, backend, folder = launch.check_board_options(options, args)
    for name in ("DISPLAY", "WAYLAND_DISPLAY"):
        os.environ.pop(name, None)
    os.environ.update(OFFSCREEN)
    near, far = socket.socketpair()
    link = access.Link("An assistant", channel=access.Channel(near, access.ANSWER_BYTES))
    server = mcp_server.Server(link, mcp_server.reserve_output(), read_only=args.read_only)
    protocol = threading.Thread(target=server.run, args=(0,), name="mcp", daemon=True)
    protocol.start()
    channel = access.Channel(far, access.REQUEST_BYTES)
    for number in (signal.SIGTERM, signal.SIGINT):
        signal.signal(number, leave)

    def serve(session):
        session.access.start_private(channel, "read" if args.read_only else "control")

    try:
        return launch.run(args, model, backend, folder, serve)
    except (OSError, ValueError, RuntimeError) as exc:
        reason = f"Could not start the emulator. {exc}"
        print(reason, file=sys.stderr)
        # Nothing is left to clean up. The client can still ask what went wrong until it leaves.
        for number in (signal.SIGTERM, signal.SIGINT):
            signal.signal(number, signal.SIG_DFL)
        channel.send({"closing": reason})
        channel.close()
        protocol.join()
        return 1


def call(args):
    if args.name is None:
        for command in commands.COMMANDS.values():
            fields = ", ".join(name + "?" * (name in command.optional) for name in command.properties)
            print(f"{command.name:<24}{command.title}" + (f"  ({fields})" if fields else ""))
        return 0
    link = access.Link("Command line", window=args.window)
    try:
        try:
            _, values = commands.check(args.name, json.loads(args.input))
        except (ValueError, RecursionError):
            raise commands.invalid("The input is not valid JSON.") from None
        link.call(1, args.name, values)
        message = None
        while message is None:
            select.select([link.channel], [link.channel] if link.channel.outgoing else [], [])
            link.channel.flush()
            message = dict(link.receive()).get(1)
    except CommandError as error:
        message = {"error": {"code": error.code, "message": str(error)}}
    except KeyboardInterrupt:
        link.cancel(1)
        return 130
    finally:
        link.close()
    if error := message.get("error"):
        print(f"{error['code']}: {error['message']}", file=sys.stderr)
        return 1
    if "image" in message:
        if args.output is None:
            print("Use --output FILE before the command to keep the picture.", file=sys.stderr)
        else:
            return write_picture(args.output, message)
    print(json.dumps(message["result"], indent=2, ensure_ascii=False))
    return 0


def write_picture(path, message):
    try:
        access.write_new(path, base64.b64decode(message["image"]))
    except OSError as exc:
        print(f"Could not write the picture. {exc}", file=sys.stderr)
        return 1
    answer = {**message["result"], "file": str(path), "type": message["image_type"]}
    print(json.dumps(answer, indent=2, ensure_ascii=False))
    return 0
