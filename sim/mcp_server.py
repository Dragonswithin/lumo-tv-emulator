# SPDX-License-Identifier: GPL-2.0-or-later
"""The Model Context Protocol for `lumo-tv-emulator mcp`.

One JSON-RPC message per line on standard input and output. The assistant's
client starts and stops this process, and there is no network listener. The
tools are the commands of sim/commands.py. A Link of sim/access.py passes
each call on to the emulator window, or to a session in this process.

One loop reads the client and the Link, so calls run beside each other and
are answered as they finish. It serves clients of the stateless revision,
whose every request names its version, and older ones that open a session
with initialize. A refused command is a tool result with isError and a
stable code. Only a broken message gets a JSON-RPC error. When the input
ends, open calls get a moment to finish and are cancelled after that.
"""

import itertools
import json
import os
import select
import sys
import time
from typing import NamedTuple

from . import commands
from .commands import CommandError

STATELESS = "2026-07-28"
# Newest first. 2025-03-26 is missing, because it obliges servers to accept batches.
SESSIONS = ("2025-11-25", "2025-06-18", "2024-11-05")
IDENTITY = {"name": "lumo-tv-emulator", "title": "Lumo TV Emulator", "version": "1.0.0"}
META = "io.modelcontextprotocol/"
LONGEST = 1 << 20  # bytes of one message
FAREWELL_SECONDS = 3
CACHE = {"ttlMs": 3_600_000, "cacheScope": "private"}

PARSE_ERROR, INVALID_REQUEST, NO_METHOD, INVALID_PARAMS, UNSUPPORTED = -32700, -32600, -32601, -32602, -32022


class Call(NamedTuple):
    """A tool call that has no answer yet."""

    identifier: object
    modern: bool
    token: object  # for progress notifications, or None


def _refuse_constant(name):
    raise ValueError(f"{name} is not JSON")


def tool_result(message):
    """The window's answer as the result of tools/call."""
    if error := message.get("error"):
        return {"content": [{"type": "text", "text": error["message"]}],
                "structuredContent": {"error": error["message"], "code": error["code"]}, "isError": True}
    text = {"type": "text", "text": json.dumps(message["result"], ensure_ascii=False)}
    if "image" in message:
        # Only as content. A client that prefers structured content would drop the picture.
        return {"content": [{"type": "image", "data": message["image"], "mimeType": message["image_type"]}, text]}
    return {"content": [text], "structuredContent": message["result"]}


class Server:
    def __init__(self, link, output, *, read_only=False):
        self.link = link
        self.output = output
        self.tools = commands.definitions(read_only=read_only)
        self.names = {tool["name"] for tool in self.tools}
        self.session = False  # whether initialize has opened one
        self.buffer = bytearray()
        self.skipping = False
        self.calls = {}
        self.numbers = itertools.count(1)

    def run(self, source):
        """Serve the file descriptor until it ends or the client stops reading."""
        ends = None
        try:
            while ends is None or (self.calls and time.monotonic() < ends):
                watch = select.poll()
                if ends is None:
                    watch.register(source, select.POLLIN)
                if (channel := self.link.channel) and channel.open:
                    watch.register(channel, select.POLLIN | (select.POLLOUT if channel.outgoing else 0))
                ready = dict(watch.poll(None if ends is None else 50))
                if source in ready:
                    if block := os.read(source, 1 << 16):
                        self.feed(block)
                    else:
                        ends = time.monotonic() + FAREWELL_SECONDS
                if self.link.channel:
                    self.link.channel.flush()
                self.collect()
        except BrokenPipeError:
            pass
        finally:
            for number in self.calls:
                self.link.cancel(number)
            self.link.close()

    def feed(self, block):
        """Answer every complete line. One that is too long is refused once and skipped."""
        start = len(self.buffer)
        self.buffer += block
        while (end := self.buffer.find(b"\n", start)) >= 0:
            line = bytes(self.buffer[:end])
            del self.buffer[:end + 1]
            start = 0
            if self.skipping:
                self.skipping = False
            elif line.strip():
                self.receive(line)
        if len(self.buffer) > LONGEST and not self.skipping:
            self.refuse(None, INVALID_REQUEST, "A message can have up to 1 MiB.")
            self.skipping = True
        if self.skipping:
            self.buffer.clear()

    def send(self, message):
        self.output.write(json.dumps({"jsonrpc": "2.0", **message}).encode() + b"\n")
        self.output.flush()

    def refuse(self, identifier, code, text, **data):
        """A protocol error. Without a usable request ID it has none, as the current revision asks."""
        known = {} if identifier is None else {"id": identifier}
        self.send({**known, "error": {"code": code, "message": text, **({"data": data} if data else {})}})

    def reply(self, identifier, modern, result):
        if modern:
            result = {**result, "resultType": "complete", "_meta": {META + "serverInfo": IDENTITY}}
        self.send({"id": identifier, "result": result})

    def receive(self, line):
        try:
            message = json.loads(line, parse_constant=_refuse_constant)
        except (ValueError, RecursionError):
            self.refuse(None, PARSE_ERROR, "The message is not valid JSON.")
            return
        if len(line) > LONGEST or not isinstance(message, dict) or message.get("jsonrpc") != "2.0":
            self.refuse(None, INVALID_REQUEST, "Expected one JSON-RPC 2.0 message of up to 1 MiB.")
            return
        identifier, method, params = message.get("id"), message.get("method"), message.get("params", {})
        if "id" not in message:
            if method == "notifications/cancelled" and isinstance(params, dict):
                self.cancel(params.get("requestId"))
        elif isinstance(identifier, bool) or not isinstance(identifier, (str, int)):
            self.refuse(None, INVALID_REQUEST, "A request ID must be a string or an integer.")
        elif "result" in message or "error" in message:
            pass  # This server sends no requests, so nobody can be answering one.
        elif not isinstance(method, str):
            self.refuse(identifier, INVALID_REQUEST, "The request names no method.")
        elif not isinstance(params, dict) or not isinstance(params.get("_meta", {}), dict):
            self.refuse(identifier, INVALID_PARAMS, "The parameters have an unexpected type.")
        else:
            self.request(identifier, method, params, params.get("_meta", {}))

    def request(self, identifier, method, params, meta):
        if method == "initialize":
            self.session = True
            self.introduce(params.get("clientInfo"))
            asked = params.get("protocolVersion")
            self.reply(identifier, False, {"protocolVersion": asked if asked in SESSIONS else SESSIONS[0],
                                           "capabilities": {"tools": {}}, "serverInfo": IDENTITY,
                                           "instructions": commands.INSTRUCTIONS})
            return
        version = meta.get(META + "protocolVersion")
        modern = version == STATELESS
        if version is None and not self.session:
            self.refuse(identifier, INVALID_PARAMS, f'Name the protocol version in _meta ("{META}protocolVersion": '
                                                    f'"{STATELESS}"), or open a session with initialize first.')
        elif version in SESSIONS and not self.session:
            self.refuse(identifier, INVALID_PARAMS, f"Protocol version {version} needs an initialize request first.")
        elif version is not None and version not in (STATELESS, *SESSIONS):
            self.refuse(identifier, UNSUPPORTED, "Unsupported protocol version",
                        supported=[STATELESS, *SESSIONS], requested=version)
        elif modern and not isinstance(meta.get(META + "clientCapabilities"), dict):
            self.refuse(identifier, INVALID_PARAMS, f'_meta must include "{META}clientCapabilities", which can be an '
                                                    "empty object.")
        elif method == "server/discover" and modern:
            self.reply(identifier, modern, {"supportedVersions": [STATELESS, *SESSIONS], "capabilities": {"tools": {}},
                                            "instructions": commands.INSTRUCTIONS, **CACHE})
        elif method == "ping" and not modern:
            self.reply(identifier, modern, {})
        elif method == "tools/list":
            self.reply(identifier, modern, {"tools": self.tools, **(CACHE if modern else {})})
        elif method == "tools/call":
            self.introduce(meta.get(META + "clientInfo"))
            self.call(identifier, modern, params, meta.get("progressToken"))
        else:
            self.refuse(identifier, NO_METHOD, f"Method not found: {method[:100]}")

    def introduce(self, client):
        """Remember the client's name. The window shows it to the user."""
        if isinstance(client, dict) and (name := client.get("title") or client.get("name")):
            self.link.label = str(name)

    def call(self, identifier, modern, params, token):
        name, arguments = params.get("name"), params.get("arguments")
        if any(type(open_call.identifier) is type(identifier) and open_call.identifier == identifier
               for open_call in self.calls.values()):
            self.refuse(identifier, INVALID_REQUEST, "Another open request has this ID.")
            return
        if not isinstance(name, str) or name not in self.names:
            self.refuse(identifier, INVALID_PARAMS, f"Unknown tool: {str(name)[:100]}")
            return
        number = next(self.numbers)
        try:
            _, arguments = commands.check(name, arguments)
            self.link.call(number, name, arguments, progress=token is not None)
        except CommandError as error:
            message = {"error": {"code": error.code, "message": str(error)}}
            self.reply(identifier, modern, tool_result(message))
            return
        self.calls[number] = Call(identifier, modern, token)

    def cancel(self, identifier):
        """Stop a call. A cancelled one is never answered."""
        for number, call in list(self.calls.items()):
            if type(call.identifier) is type(identifier) and call.identifier == identifier:
                del self.calls[number]
                self.link.cancel(number)

    def collect(self):
        """Pass on what the window has answered since the last look."""
        for number, message in self.link.receive():
            if (call := self.calls.get(number)) is None:
                continue
            if "progress" in message:
                done, total = message["progress"]
                self.send({"method": "notifications/progress",
                           "params": {"progressToken": call.token, "progress": done, "total": total}})
            else:
                del self.calls[number]
                self.reply(call.identifier, call.modern, tool_result(message))


def reserve_output():
    """Keep standard output for the protocol. Later prints of any library go to standard error."""
    output = os.fdopen(os.dup(1), "wb")
    os.dup2(2, 1)
    sys.stdout = sys.stderr
    return output
