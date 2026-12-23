# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the Model Context Protocol of `lumo-tv-emulator mcp`.

Covers sim/mcp_server.py with a made-up window: both generations of the
protocol, damaged messages, results, progress, cancelled calls and the end
of the input. Whole processes are in tests/test_command_line.py.
"""

import io
import json
import os
import threading
import time
import unittest
from unittest.mock import patch

from sim import commands, mcp_server
from sim.commands import CommandError
from sim.mcp_server import META, SESSIONS, STATELESS

MODERN = {META + "protocolVersion": STATELESS, META + "clientCapabilities": {},
          META + "clientInfo": {"name": "modern-client", "version": "1"}}


class Window:
    """Stands in for the Link to a window and remembers what reached it."""

    channel = None

    def __init__(self):
        self.label = "An assistant"
        self.calls, self.cancelled, self.answers = {}, [], []
        self.refusal = None
        self.closed = False

    def call(self, number, name, arguments, *, progress=False):
        if self.refusal:
            raise self.refusal
        self.calls[number] = name, arguments, progress

    def cancel(self, number):
        self.cancelled.append(number)

    def receive(self):
        answers, self.answers = self.answers, []
        return answers

    def close(self):
        self.closed = True


class Protocol(unittest.TestCase):
    def setUp(self):
        self.window = Window()
        self.output = io.BytesIO()
        self.server = mcp_server.Server(self.window, self.output)

    def sent(self):
        """Every message since the last look. Each has to be one line."""
        lines = self.output.getvalue().splitlines(keepends=True)
        self.output.seek(0)
        self.output.truncate()
        self.assertTrue(all(line.endswith(b"\n") for line in lines))
        messages = [json.loads(line) for line in lines]
        self.assertTrue(all(message.pop("jsonrpc") == "2.0" for message in messages))
        return messages

    def ask(self, method, params=None, number=1, **extra):
        self.server.feed(json.dumps({"jsonrpc": "2.0", "id": number, "method": method,
                                     **({} if params is None else {"params": params}), **extra}).encode() + b"\n")
        return self.sent()

    def answer(self, method, params=None, number=1):
        (message,) = self.ask(method, params, number)
        self.assertEqual(message["id"], number)
        return message["result"]

    def problem(self, method, params=None, code=-32602, text="", number=1):
        (message,) = self.ask(method, params, number)
        self.assertEqual((message["id"], message["error"]["code"]), (number, code), message)
        self.assertIn(text, message["error"]["message"])
        return message["error"]

    def open_session(self, version=SESSIONS[0], **client):
        return self.answer("initialize", {"protocolVersion": version, "capabilities": {},
                                          "clientInfo": client or {"name": "client"}})

    def tool(self, number, name="emulator_wait", arguments=None, **meta):
        arguments = {"condition": "on"} if arguments is None else arguments
        extra = {"_meta": meta} if meta else {}
        return self.ask("tools/call", {"name": name, "arguments": arguments, **extra}, number)


class Sessions(Protocol):
    def test_initialize_list_and_ping(self):
        for asked in SESSIONS:
            self.assertEqual(self.open_session(asked)["protocolVersion"], asked)
        result = self.open_session("1999-01-01", name="claude-code", title="Claude Code")
        self.assertEqual(result["protocolVersion"], SESSIONS[0])
        self.assertEqual(result["serverInfo"]["name"], "lumo-tv-emulator")
        self.assertEqual(result["instructions"], commands.INSTRUCTIONS)
        self.assertEqual(self.window.label, "Claude Code")
        self.assertEqual(self.ask("notifications/initialized", number=1)[0]["error"]["code"], -32601)
        self.server.feed(b'{"jsonrpc": "2.0", "method": "notifications/initialized"}\n')
        self.server.feed(b'{"jsonrpc": "2.0", "method": "notifications/unknown", "params": [1]}\n')
        self.assertEqual(self.sent(), [])
        self.assertEqual(self.answer("ping"), {})
        self.assertEqual(self.answer("tools/list", {}), {"tools": commands.definitions()})

    def test_a_session_has_to_be_opened(self):
        self.problem("tools/list", text="open a session with initialize first")
        self.problem("ping", {}, text="open a session with initialize first")
        self.problem("tools/list", {"_meta": {META + "protocolVersion": SESSIONS[1]}},
                     text="needs an initialize request first")
        self.open_session()
        self.answer("tools/list", {"_meta": {META + "protocolVersion": SESSIONS[1]}})

    def test_stateless_requests(self):
        result = self.answer("server/discover", {"_meta": MODERN})
        self.assertEqual(result["supportedVersions"], [STATELESS, *SESSIONS])
        self.assertEqual((result["resultType"], result["capabilities"]), ("complete", {"tools": {}}))
        self.assertEqual(result["instructions"], commands.INSTRUCTIONS)
        self.assertEqual(result["_meta"][META + "serverInfo"], mcp_server.IDENTITY)
        result = self.answer("tools/list", {"_meta": MODERN})
        self.assertEqual((result["tools"], result["resultType"]), (commands.definitions(), "complete"))
        self.assertGreater(result["ttlMs"], 0)
        self.problem("ping", {"_meta": MODERN}, -32601)
        self.problem("tools/list", {"_meta": {META + "protocolVersion": STATELESS}}, text="clientCapabilities")
        error = self.problem("tools/list", {"_meta": {**MODERN, META + "protocolVersion": "2030-01-01"}}, -32022)
        self.assertEqual(error["data"], {"supported": [STATELESS, *SESSIONS], "requested": "2030-01-01"})
        self.assertEqual(self.tool(5, **MODERN), [])
        self.assertEqual(self.window.label, "modern-client")
        self.assertEqual(self.window.calls, {1: ("emulator_wait", {"condition": "on"}, False)})
        self.window.answers = [(1, {"id": 1, "result": {"met": True}})]
        self.server.collect()
        (message,) = self.sent()
        self.assertEqual((message["id"], message["result"]["resultType"]), (5, "complete"))
        self.assertEqual(message["result"]["structuredContent"], {"met": True})

    def test_read_only_offers_only_reads(self):
        self.server = mcp_server.Server(self.window, self.output, read_only=True)
        self.open_session()
        self.assertTrue(all(tool["annotations"]["readOnlyHint"] for tool in self.answer("tools/list")["tools"]))
        self.problem("tools/call", {"name": "emulator_press_keys", "arguments": {"keys": ["ok"]}}, text="Unknown tool")
        self.assertEqual(self.window.calls, {})


class Messages(Protocol):
    def broken(self, line, code, text):
        with self.subTest(line[:60]):
            self.server.feed(line + b"\n")
            (message,) = self.sent()
            self.assertNotIn("id", message)
            self.assertEqual(message["error"]["code"], code)
            self.assertIn(text, message["error"]["message"])

    def test_damaged_messages(self):
        self.broken(b"hello", -32700, "not valid JSON")
        self.broken(b"\xff\xfe", -32700, "not valid JSON")
        self.broken(b"[" * 100_000, -32700, "not valid JSON")
        self.broken(b'{"jsonrpc": "2.0", "id": 1, "method": "ping", "params": {"x": NaN}}', -32700, "not valid JSON")
        for line in (b"[]", b'"text"', b'{"id": 1, "method": "ping"}', b'{"jsonrpc": "1.0", "id": 1, "method": "ping"}',
                     b'[{"jsonrpc": "2.0", "id": 1, "method": "ping"}]'):
            self.broken(line, -32600, "Expected one JSON-RPC 2.0 message")
        for identifier in (b"null", b"true", b"1.5", b"[1]", b"{}"):
            self.broken(b'{"jsonrpc": "2.0", "id": ' + identifier + b', "method": "ping"}', -32600,
                        "a string or an integer")
        self.server.feed(b"\n  \n")
        self.server.feed(b'{"jsonrpc": "2.0", "id": 1, "result": {}}\n')
        self.assertEqual(self.sent(), [])
        self.problem(None, code=-32600, text="names no method")
        self.problem("ping", [1], text="unexpected type")
        self.problem("ping", {"_meta": 5}, text="unexpected type")
        self.open_session()
        self.problem("resources/list", code=-32601, text="Method not found: resources/list")

    def test_a_long_line_is_refused_once_and_skipped(self):
        self.open_session()
        for _ in range(40):
            self.server.feed(b"x" * 50_000)
        self.assertEqual([m["error"]["code"] for m in self.sent()], [-32600])
        self.server.feed(b'tail\n{"jsonrpc": "2.0", "id": 2, "method": "ping"}\n')
        self.assertEqual(self.sent(), [{"id": 2, "result": {}}])
        whole = json.dumps({"jsonrpc": "2.0", "id": 3, "method": "ping", "params": {"x": "y" * mcp_server.LONGEST}})
        self.server.feed(whole.encode() + b"\n")
        self.assertEqual([m["error"]["code"] for m in self.sent()], [-32600])

    def test_messages_in_pieces(self):
        self.open_session()
        for byte in b'{"jsonrpc": "2.0", "id": "a", "method": "ping"}\r\n':
            self.server.feed(bytes([byte]))
        self.assertEqual(self.sent(), [{"id": "a", "result": {}}])


class Calls(Protocol):
    def setUp(self):
        super().setUp()
        self.open_session()

    def finish(self, number, **message):
        self.window.answers = [(number, {"id": number, **message})]
        self.server.collect()
        return self.sent()

    def test_results(self):
        self.assertEqual(self.tool("a"), [])
        self.assertEqual(self.finish(1, result={"shown": "HDMI 1 · é"}), [{"id": "a", "result": {
            "content": [{"type": "text", "text": '{"shown": "HDMI 1 · é"}'}],
            "structuredContent": {"shown": "HDMI 1 · é"}}}])
        self.tool("b")
        self.assertEqual(self.finish(2, error={"code": "busy", "message": "Wait."}), [{"id": "b", "result": {
            "content": [{"type": "text", "text": "Wait."}], "structuredContent": {"error": "Wait.", "code": "busy"},
            "isError": True}}])
        self.tool("c", "emulator_capture", {})
        answer = self.finish(3, result={"width": 1}, image="iVBORw==", image_type="image/png")
        self.assertEqual(answer, [{"id": "c", "result": {
            "content": [{"type": "image", "data": "iVBORw==", "mimeType": "image/png"},
                        {"type": "text", "text": '{"width": 1}'}]}}])
        self.assertEqual(self.finish(3, result={"twice": True}), [])

    def test_refusals_before_the_window(self):
        for name in ("emulator_quit", None, 5):
            self.problem("tools/call", {"name": name}, text="Unknown tool")
        for arguments, text in (({"condition": "never"}, "condition must be one of"), ([], "must be an object"),
                                ({"condition": "on", "card": "x"}, "Unknown arguments: card")):
            (message,) = self.tool(1, arguments=arguments)
            self.assertTrue(message["result"]["isError"])
            self.assertEqual(message["result"]["structuredContent"]["code"], "invalid_input")
            self.assertIn(text, message["result"]["content"][0]["text"])
        self.assertEqual(self.window.calls, {})
        self.window.refusal = CommandError("not_ready", "No window.")
        (message,) = self.tool(1)
        self.assertEqual(message["result"]["structuredContent"], {"error": "No window.", "code": "not_ready"})
        self.assertEqual(self.server.calls, {})

    def test_answers_find_their_request(self):
        self.tool(1)
        self.tool("1")
        self.problem("tools/call", {"name": "emulator_status"}, -32600, "has this ID")
        self.assertEqual(self.finish(2, result={})[0]["id"], "1")
        self.assertEqual(self.finish(1, result={})[0]["id"], 1)
        self.assertEqual(self.tool(1), [])  # an ID is free again after its answer

    def test_cancel(self):
        self.tool(1)
        self.tool("1")
        for identifier in ("1", "1", 7, None):
            self.server.feed(json.dumps({"jsonrpc": "2.0", "method": "notifications/cancelled",
                                         "params": {"requestId": identifier}}).encode() + b"\n")
        self.assertEqual(self.window.cancelled, [2])
        self.assertEqual(self.finish(2, result={}), [])
        self.assertEqual(self.finish(1, result={})[0]["id"], 1)

    def test_progress_only_with_a_token(self):
        self.tool(1, progressToken=0)
        self.tool(2)
        self.assertEqual([call[2] for call in self.window.calls.values()], [True, False])
        self.assertEqual(self.finish(1, progress=[3, 10]), [{"method": "notifications/progress", "params": {
            "progressToken": 0, "progress": 3, "total": 10}}])
        self.assertEqual(self.finish(1, result={})[0]["id"], 1)


class Input(unittest.TestCase):
    """The loop over a real pipe."""

    def setUp(self):
        self.window = Window()
        source, self.sink = os.pipe()
        self.addCleanup(os.close, source)
        self.addCleanup(lambda: self.sink is None or os.close(self.sink))
        self.output = io.BytesIO()
        self.server = mcp_server.Server(self.window, self.output)
        self.thread = threading.Thread(target=self.server.run, args=(source,))

    def end(self):
        os.close(self.sink)
        self.sink = None

    def request(self, method, number, **params):
        message = {"jsonrpc": "2.0", "id": number, "method": method, "params": params}
        os.write(self.sink, json.dumps(message).encode() + b"\n")

    def test_waits_a_moment_for_open_calls_and_cancels_the_rest(self):
        self.request("initialize", 1, protocolVersion=SESSIONS[0])
        self.request("tools/call", 2, name="emulator_status")
        self.request("tools/call", 3, name="emulator_wait", arguments={"condition": "on"})
        self.window.answers = [(1, {"id": 1, "result": {"done": True}})]
        self.window.receive = lambda real=self.window.receive: real() if 1 in self.server.calls else []
        self.end()
        start = time.monotonic()
        with patch.object(mcp_server, "FAREWELL_SECONDS", 0.2):
            self.thread.start()
            self.thread.join(10)
        self.assertFalse(self.thread.is_alive())
        self.assertGreater(time.monotonic() - start, 0.15)
        self.assertEqual([json.loads(line)["id"] for line in self.output.getvalue().splitlines()], [1, 2])
        self.assertEqual((self.window.cancelled, self.window.closed), ([2], True))

    def test_ends_at_once_without_open_calls(self):
        self.end()
        self.thread.start()
        self.thread.join(2)
        self.assertFalse(self.thread.is_alive())
        self.assertTrue(self.window.closed)

    def test_ends_when_nobody_reads_the_answers(self):
        class Gone(io.BytesIO):
            def flush(self):
                raise BrokenPipeError
        self.server.output = Gone()
        self.request("initialize", 1, protocolVersion=SESSIONS[0])
        self.thread.start()
        self.thread.join(2)
        self.assertFalse(self.thread.is_alive())
        self.assertTrue(self.window.closed)


if __name__ == "__main__":
    unittest.main()
