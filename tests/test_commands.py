# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the list of commands for assistants and the checks on their input.

Covers sim/commands.py without a window: names, hints and texts, the match
with the board's own keys, sockets and signals, and every kind of refusal.
What the commands do is in tests/test_window_commands.py.
"""

import json
import unittest

from sim import board_monitor, commands, sx7a_cables as cables, sx7a_cec as cec, sx7a_remote as infrared
from sim import sx7a_signals as signals
from sim.commands import COMMANDS, INVALID, UNKNOWN, CommandError, check

READS = {"emulator_status", "emulator_read_board", "emulator_capture", "emulator_wait"}
CHANGES = {"emulator_press_keys", "emulator_hold_buttons", "emulator_connect", "emulator_set_light",
           "emulator_power", "emulator_save"}


class List(unittest.TestCase):
    def test_exact_commands(self):
        # Opening firmware, the network choice and ending a session belong to
        # the user. A new command needs a decision, not only a passing test.
        self.assertEqual({c.name for c in COMMANDS.values() if c.reads}, READS)
        self.assertEqual({c.name for c in COMMANDS.values() if not c.reads}, CHANGES)
        self.assertEqual([tool["name"] for tool in commands.definitions(read_only=True)],
                         [name for name in COMMANDS if name in READS])

    def test_definitions(self):
        for tool in commands.definitions():
            with self.subTest(tool["name"]):
                schema, notes = tool["inputSchema"], tool["annotations"]
                self.assertLess(len(tool["description"]), 2000)
                self.assertEqual((schema["type"], schema["additionalProperties"]), ("object", False))
                self.assertLessEqual(set(schema["required"]), set(schema["properties"]))
                self.assertEqual(notes["readOnlyHint"], tool["name"] in READS)
                self.assertFalse(notes["openWorldHint"])
                self.assertFalse(notes["readOnlyHint"] and notes["destructiveHint"])
                self.assertEqual(notes["title"], tool["title"])
                self.assertLessEqual(set(COMMANDS[tool["name"]].optional), set(schema["properties"]))
        json.dumps(commands.definitions(), allow_nan=False)
        self.assertLess(len(commands.INSTRUCTIONS), 2000)
        self.assertIn("never reaches a physical TV", commands.INSTRUCTIONS)

    def test_digest_follows_the_list(self):
        self.assertEqual(commands.digest(), commands.digest())
        self.assertNotEqual(commands.digest(), commands.hashlib.sha256(b"[]").hexdigest()[:16])

    def test_every_name_has_its_counterpart_on_the_board(self):
        self.assertLessEqual(set(commands.KEYS.values()), set(infrared.COMMANDS))
        self.assertIn("volume-up", commands.KEYS)
        for port, socket in zip(commands.SOCKETS, cables.SOCKETS, strict=True):
            patterns = 2 if port in commands.HDMI_PORTS else 0
            self.assertEqual(len(commands.SOCKETS[port]), 1 + len(socket.devices) + patterns, port)
        self.assertEqual(len(commands.COLORS), len(signals.COLORS))
        self.assertEqual(len(commands.AUDIO), 1 + cables.SOUNDS)
        self.assertEqual(len(commands.CEC_DEVICES), len(cec.KINDS))
        self.assertLess(set(board_monitor.TOPICS), set(commands.TOPICS))


class Input(unittest.TestCase):
    def refused(self, name, arguments, code, text):
        with self.subTest(name=name, arguments=arguments), self.assertRaises(CommandError) as caught:
            check(name, arguments)
        self.assertEqual(caught.exception.code, code)
        self.assertIn(text, str(caught.exception))

    def test_valid_input(self):
        command, values = check("emulator_wait", {"condition": "standby", "seconds": 30.0})
        self.assertEqual((command.name, values), ("emulator_wait", {"condition": "standby", "seconds": 30}))
        self.assertIsInstance(values["seconds"], int)
        self.assertEqual(check("emulator_status", None)[1], {})
        check("emulator_press_keys", {"keys": ["down"] * commands.MAX_KEYS})
        check("emulator_press_keys", {"text": "x" * commands.MAX_TEXT})
        check("emulator_hold_buttons", {"buttons": ["input", "volume-down"], "seconds": 10.5, "confirm_reset": True})

    def test_unknown_names(self):
        for name in ("emulator_open_card", "emulator_network", "", None, ["emulator_status"]):
            self.refused(name, {}, UNKNOWN, "Available: emulator_status, ")
        self.refused("emulator_status", {"card": "x.img"}, INVALID,
                     "Unknown arguments: card. emulator_status accepts nothing.")
        self.refused("emulator_power", {"action": "standby", "network": "both"}, INVALID,
                     "accepts action, cores, clock_divisor.")

    def test_wrong_shapes(self):
        self.refused("emulator_status", [], INVALID, "The arguments must be an object.")
        self.refused("emulator_wait", {}, INVALID, "Missing arguments: condition.")
        self.refused("emulator_wait", {"condition": 5}, INVALID, "condition must be a string.")
        self.refused("emulator_wait", {"condition": "standby", "seconds": True}, INVALID, "seconds must be an integer.")
        self.refused("emulator_wait", {"condition": "standby", "seconds": 1.5}, INVALID, "seconds must be an integer.")
        self.refused("emulator_hold_buttons", {"buttons": "input", "seconds": 1}, INVALID, "buttons must be an array.")
        self.refused("emulator_hold_buttons", {"buttons": ["input"], "seconds": "1"}, INVALID,
                     "seconds must be a number.")
        self.refused("emulator_hold_buttons", {"buttons": ["input"], "seconds": 1, "confirm_reset": 1}, INVALID,
                     "confirm_reset must be a boolean.")
        self.refused("emulator_press_keys", {"keys": [["down"]]}, INVALID, "Each item in keys must be a string.")

    def test_values_outside_the_limits(self):
        self.refused("emulator_wait", {"condition": "reboot"}, INVALID, "condition must be one of: standby, on, ")
        self.refused("emulator_wait", {"condition": "on", "seconds": 0}, INVALID, "seconds must be at least 1.")
        self.refused("emulator_wait", {"condition": "on", "seconds": 121}, INVALID, "seconds must be at most 120.")
        for seconds, text in ((0.1, "at least 0.2"), (16, "at most 15"), (float("nan"), "at least 0.2"),
                              (float("inf"), "at most 15"), (float("-inf"), "at least 0.2")):
            self.refused("emulator_hold_buttons", {"buttons": ["input"], "seconds": seconds}, INVALID, text)
        self.refused("emulator_capture", {"width": 4000}, INVALID, "width must be at most 1920.")
        self.refused("emulator_set_light", {"level": 4096}, INVALID, "level must be at most 4095.")
        self.refused("emulator_power", {"action": "cold-boot", "clock_divisor": 3}, INVALID,
                     "must be one of: 1, 2, 4, 6, 8, 16.")
        self.refused("emulator_press_keys", {"keys": []}, INVALID, "keys takes 1 to 10 items.")
        self.refused("emulator_press_keys", {"keys": ["down"] * 11}, INVALID, "keys takes 1 to 10 items.")
        self.refused("emulator_press_keys", {"keys": ["factory-reset"]}, INVALID,
                     "Each item in keys must be one of: up, down, ")
        self.refused("emulator_press_keys", {"text": ""}, INVALID, "text takes 1 to 200 characters.")
        self.refused("emulator_press_keys", {"text": "x" * 201}, INVALID, "text takes 1 to 200 characters.")
        self.refused("emulator_read_board", {"topics": ["layers", "layers"]}, INVALID,
                     "topics must not repeat an item.")
        self.refused("emulator_read_board", {"topics": list(commands.TOPICS)}, INVALID, "topics takes 1 to 4 items.")
        self.refused("emulator_save", {"what": "log", "file": "a.txt"}, INVALID, "what must be one of: picture, card.")


if __name__ == "__main__":
    unittest.main()
