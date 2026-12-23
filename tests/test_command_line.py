# SPDX-License-Identifier: GPL-2.0-or-later
"""Check `lumo-tv-emulator mcp` and `call` as whole processes.

Starts the launcher the way an assistant's client does: joined to an open
window, with a hardware bench of its own, without any window and after a
failed start. The window under test is offscreen in this process. No CPU
guest and no demo is started. The protocol's details are in
tests/test_mcp_server.py.
"""

import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest

from tests.test_window_commands import Desktop  # skips without PySide6

from sim import commands, mcp_server, profile
from sim.access_setup import NAME, PROGRAM, SetupCard, settings, shell_command
from sim.command_line import OFFSCREEN
from tests.test_access import Runtime

BROKEN_START = """
import sys
from sim import __main__ as launch, command_line
def run(*_):
    print("a stray print of a library")
    raise OSError("No space for a copy")
launch.run = run
sys.exit(command_line.main(["mcp", "--bench"]))
"""


class Process:
    """One run of the launcher, read without blocking so that a window in this process stays alive."""

    def __init__(self, test, *command):
        self.errors = test.enterContext(tempfile.TemporaryFile(dir=test.home))
        home = str(test.home)
        # own sessions must not need any of these, and tests must not touch the user's files
        env = {key: value for key, value in os.environ.items() if key not in ("DISPLAY", "WAYLAND_DISPLAY", *OFFSCREEN)}
        env.update(XDG_CONFIG_HOME=home, XDG_DATA_HOME=home, XDG_CACHE_HOME=home, PULSE_SERVER=f"unix:{home}/none",
                   DBUS_SESSION_BUS_ADDRESS=f"unix:path={home}/none")
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.errors,
                                        cwd=profile.PROJECT, env=env)
        test.addCleanup(self.stop)
        os.set_blocking(self.process.stdout.fileno(), False)
        self.output = b""

    def stop(self):
        self.process.kill()
        self.process.wait()
        self.process.stdin.close()
        self.process.stdout.close()

    def read(self):
        while block := self.process.stdout.read():
            self.output += block
        return self.output

    def ended(self):
        self.read()
        return self.process.poll() is not None

    def problem(self):
        self.errors.seek(0)
        return self.errors.read().decode()


class Client(Process):
    def __init__(self, test, *arguments, command=None):
        super().__init__(test, *(command or (str(PROGRAM), "mcp", *arguments)))
        self.test, self.number = test, 0

    def request(self, method, **params):
        self.number += 1
        self.process.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.number, "method": method,
                                             "params": params}).encode() + b"\n")
        self.process.stdin.flush()
        found = []

        def answered():
            found[:] = [m for m in map(json.loads, self.read().splitlines(keepends=True)[:self.output.count(b"\n")])
                        if m.get("id") == self.number]
            self.test.assertIsNone(self.process.poll(), self.problem())
            return found
        self.test.until(answered, 60)
        return found[0]["result"]

    def open(self):
        return self.request("initialize", protocolVersion=mcp_server.SESSIONS[0], capabilities={},
                            clientInfo={"name": "process-test"})

    def tool(self, name, **arguments):
        result = self.request("tools/call", name=name, arguments=arguments)
        return result.get("structuredContent", result)

    def leave(self):
        """Close the input, as clients do. The process has to end by itself."""
        self.process.stdin.close()
        self.test.until(self.ended, 30)
        return self.process.returncode


class Joined(Desktop):
    def test_an_assistant_works_in_the_open_window(self):
        client = Client(self)
        self.assertEqual(client.open()["serverInfo"]["name"], NAME)
        self.assertEqual(client.request("tools/list")["tools"], commands.definitions())
        self.ready()
        answer = client.tool("emulator_status")
        self.assertEqual((answer["session"], answer["runs"]), (f"{os.getpid()}-1", "hardware bench"))
        self.assertEqual(self.session.access.assistant.names, ["process-test"])
        self.assertEqual(client.tool("emulator_press_keys", keys=["volume-down"])["transmitted"], 1)
        self.assertEqual(self.board.last_key, "volumedown")
        self.until(lambda: self.window.current)
        picture, text = client.tool("emulator_capture", width=320)["content"]
        self.assertEqual((picture["type"], picture["mimeType"], json.loads(text["text"])["width"]),
                         ("image", "image/png", 320))
        self.session.access.choose("off")
        self.assertEqual(client.tool("emulator_status")["code"], "not_ready")
        self.session.access.choose("read")
        self.assertFalse(client.tool("emulator_status")["changes_allowed"])  # the next call joins again
        self.assertEqual((client.leave(), client.problem()), (0, ""))
        self.until(lambda: not self.session.access.assistant.names)
        self.assertTrue(self.window.isVisible() and not self.board.error)

    def test_a_killed_client_lets_go(self):
        client = Client(self)
        client.open()
        self.ready()
        client.process.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 9, "method": "tools/call", "params": {
            "name": "emulator_hold_buttons", "arguments": {"buttons": ["volume-up"], "seconds": 15}}}).encode() + b"\n")
        client.process.stdin.flush()
        self.until(lambda: self.board.keypad.mask, 60)
        client.process.kill()
        self.until(lambda: not self.session.access.assistant.clients)
        self.assertEqual(self.board.keypad.mask, 0)
        self.assertTrue(self.window.isVisible() and not self.board.error)

    def call(self, *arguments):
        process = Process(self, str(PROGRAM), "call", *arguments)
        self.until(process.ended, 60)
        return process.process.returncode, process.output.decode(), process.problem()

    def test_a_script_uses_the_same_commands(self):
        self.ready()
        code, output, problem = self.call("emulator_status")
        self.assertEqual((code, problem, json.loads(output)["tv"]), (0, "", "VIZIO M60-D1"))
        code, output, _ = self.call("--window", str(os.getpid()), "emulator_press_keys", '{"keys": ["hdmi4"]}')
        self.assertEqual((code, json.loads(output)["transmitted"], self.board.port), (0, 1, 3))
        for arguments, text in ((("emulator_press_keys", '{"keys": ["reset"]}'), "invalid_input: Each item in keys"),
                                (("emulator_press_keys", "{keys}"), "invalid_input: The input is not valid JSON."),
                                (("emulator_quit",), "unknown_tool: ")):
            code, output, problem = self.call(*arguments)
            self.assertEqual((code, output), (1, ""))
            self.assertIn(text, problem)
        self.ask("emulator_press_keys", keys=["hdmi1"])
        self.until(lambda: self.window.current)
        path = self.home / "tv.png"
        code, output, problem = self.call("--output", str(path), "emulator_capture")
        self.assertEqual((code, json.loads(output)["file"]), (0, str(path)))
        data = path.read_bytes()
        self.assertTrue(data.startswith(b"\x89PNG"))
        code, output, problem = self.call("--output", str(path), "emulator_capture")
        self.assertEqual((code, output, path.read_bytes()), (1, "", data))
        self.assertIn("Could not write the picture.", problem)

    def test_the_setup_card_tests_the_real_command(self):
        self.link.close()
        card = SetupCard(self.window, "control")
        self.addCleanup(card.close)
        card.show()
        self.assertEqual(json.loads(settings())["mcpServers"][NAME], {"command": str(PROGRAM), "args": ["mcp"]})
        self.assertTrue(shell_command().endswith(f"{NAME} -- {PROGRAM} mcp"))
        card.test.click()
        self.assertFalse(card.test.isEnabled())
        card.timeout.start(60_000)  # patience for a busy test machine
        self.until(lambda: card.test.isEnabled(), 60)
        self.assertEqual(card.result.text(), "Connected. 10 tools are ready, and the TV answered.")
        self.until(lambda: not self.session.access.assistant.clients)
        self.session.access.choose("off")
        card.test.click()
        card.timeout.start(60_000)
        self.until(lambda: card.test.isEnabled(), 60)
        self.assertIn("does not allow AI access", card.result.text())
        self.assertTrue(card.result.property("warning"))
        card.test.click()
        process = card.process
        card.reject()
        self.assertEqual(process.state(), process.ProcessState.NotRunning)


class Alone(Runtime):
    """No window is open."""

    def until(self, condition, seconds):
        limit = time.monotonic() + seconds
        while not (result := condition()):
            self.assertLess(time.monotonic(), limit, "Nothing happened in time.")
            time.sleep(.005)
        return result

    def test_own_bench(self):
        client = Client(self, "--bench")
        client.open()
        self.assertEqual(len(client.request("tools/list")["tools"]), len(commands.COMMANDS))
        self.assertTrue(client.tool("emulator_wait", condition="hdmi", port="hdmi1", seconds=60)["met"])
        answer = client.tool("emulator_status")
        self.assertEqual((answer["runs"], answer["changes_allowed"], answer["save_folder"]),
                         ("hardware bench", True, False))
        answer = client.tool("emulator_connect", port="hdmi2", device="moving-pattern")
        self.assertEqual(answer["device"], "moving-pattern")
        self.assertFalse(self.folder.exists())  # nobody else can join
        self.assertEqual(client.leave(), 0)
        self.assertTrue(all(json.loads(line)["jsonrpc"] == "2.0" for line in client.output.splitlines()))

    def test_own_bench_for_reading_ends_on_a_signal(self):
        client = Client(self, "--bench", "--read-only")
        client.open()
        self.assertTrue(all(tool["annotations"]["readOnlyHint"] for tool in client.request("tools/list")["tools"]))
        self.assertFalse(client.tool("emulator_status")["changes_allowed"])
        client.process.send_signal(signal.SIGTERM)
        self.until(client.ended, 30)
        self.assertEqual(client.process.returncode, 0)

    def test_without_a_window(self):
        client = Client(self)
        client.open()
        answer = client.tool("emulator_status")
        self.assertEqual(answer["code"], "not_ready")
        self.assertIn("No open emulator window allows AI access.", answer["error"])
        self.assertEqual(client.leave(), 0)

    def test_a_failed_start_is_explained(self):
        client = Client(self, command=(sys.executable, "-B", "-c", BROKEN_START))
        client.open()
        for _ in range(2):
            self.assertEqual(client.tool("emulator_status"),
                             {"error": "Could not start the emulator. No space for a copy", "code": "not_ready"})
        self.assertIn("a stray print of a library", client.problem())
        self.assertEqual(client.leave(), 1)

    def test_usage(self):
        for arguments, text in ((("mcp", "--network", "wifi"), "Options for a TV need --bench, --demo or --card."),
                                (("mcp", "--bench", "--window", "1"), "not allowed with argument"),
                                (("mcp", "--bench", "--save-folder", "/nowhere/at/all"), "needs an existing folder."),
                                (("mcp", "--bench", "--update", "x.zip"), "Use --card BASE_IMAGE with --update."),
                                (("call", "--output", "x.png", "emulator_status"), "--output keeps the picture")):
            process = Process(self, str(PROGRAM), *arguments)
            self.until(process.ended, 60)
            self.assertEqual((process.process.returncode, process.output), (2, b""))
            self.assertIn(text, process.problem())
        process = Process(self, str(PROGRAM), "call")
        self.until(process.ended, 60)
        self.assertEqual([line.split()[0] for line in process.output.decode().splitlines()], list(commands.COMMANDS))


if __name__ == "__main__":
    unittest.main()
