# SPDX-License-Identifier: GPL-2.0-or-later
"""Check who may do what in a window that allows AI access.

Covers sim/assistant.py with real connections and made-up actions: the
user's choice, one change at a time, cancelled and lost clients, a replaced
TV session, mistakes in an action and progress. The real actions are in
tests/test_window_commands.py.
"""

import contextlib
import io
import os
import socket
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from sim import access, assistant, commands
from sim.commands import BUSY, CHANGED, FAILED, FORBIDDEN, INVALID, NOT_READY, Answer, CommandError
from tests.test_access import Runtime


def screen():
    """A window with the few things that Assistant and Desk use."""
    return SimpleNamespace(board=SimpleNamespace(error=""), inputs=SimpleNamespace(record=lambda text: None))


class Room(Runtime):
    def setUp(self):
        super().setUp()
        self.session = SimpleNamespace(window=screen())
        self.gate = self.closed = 0
        self.actions = {name: lambda desk, **values: {"session": desk.token, "got": values}
                        for name in commands.COMMANDS}
        self.actions["emulator_wait"] = self.actions["emulator_power"] = self.waiting
        self.desk = assistant.Assistant(self.session, self.actions)
        self.addCleanup(self.desk.close, "The test has ended.")

    def waiting(self, desk, **values):
        try:
            step = 0
            while not self.gate:
                step += 1
                desk.progress(step, 100)
                yield
            return {"done": True}
        finally:
            self.closed += 1

    def join(self, label="Test"):
        link = access.Link(label)
        self.addCleanup(link.close)
        return link

    def turn(self, *links, rounds=4):
        """Let both sides exchange everything they have. Returns the answers."""
        answers = []
        for _ in range(rounds):
            self.desk.poll()
            for link in links:
                answers += link.receive()
        return answers

    def ask(self, link, name="emulator_status", number=1, **values):
        link.call(number, name, values)
        (got, message), = self.turn(link)
        self.assertEqual(got, number)
        return message

    def refused(self, message, code, text):
        self.assertEqual(message["error"]["code"], code, message)
        self.assertIn(text, message["error"]["message"])


class Choice(Room):
    def test_off_until_the_user_allows_it(self):
        link = self.join()
        self.desk.poll()
        self.assertFalse(self.folder.exists())
        self.desk.allow("read")
        self.assertEqual(self.ask(link)["result"]["session"], f"{os.getpid()}-1")
        self.assertEqual(self.desk.names, ["Test"])
        self.desk.allow("off")
        self.assertEqual((self.desk.names, list(self.folder.iterdir())), ([], []))
        link.receive()
        with self.assertRaisesRegex(CommandError, "No open emulator window"):
            link.call(2, "emulator_status", {})
        with self.assertRaises(ValueError):
            self.desk.allow("everything")

    def test_reading_does_not_allow_changes(self):
        self.desk.allow("read")
        link = self.join()
        self.refused(self.ask(link, "emulator_press_keys", keys=["ok"]), FORBIDDEN, "AI access → Read and control")
        self.assertIn("result", self.ask(link, "emulator_read_board", topics=["layers"]))
        self.desk.allow("control")
        self.assertEqual(self.ask(link, "emulator_press_keys", keys=["ok"])["result"]["got"], {"keys": ["ok"]})

    def test_a_running_change_ends_when_the_user_limits_it(self):
        self.desk.allow("control")
        link = self.join()
        link.call(1, "emulator_power", {"action": "standby"})
        self.assertEqual(self.turn(link), [])
        self.desk.allow("read")
        self.refused(dict(self.turn(link))[1], FORBIDDEN, "limited AI access to reading. This command may have had")
        self.assertEqual((self.closed, self.desk.jobs), (1, []))

    def test_every_command_needs_an_action(self):
        self.actions.pop("emulator_save")
        with self.assertRaises(ValueError):
            assistant.Assistant(self.session, self.actions)


class Calls(Room):
    def setUp(self):
        super().setUp()
        self.desk.allow("control")

    def test_reads_run_together_and_changes_one_by_one(self):
        first, second = self.join("One"), self.join("Two")
        first.call(1, "emulator_wait", {"condition": "on"})
        first.call(2, "emulator_power", {"action": "wake"})
        self.assertEqual(self.turn(first, second), [])
        self.assertIn("result", self.ask(second, number=1))
        self.refused(self.ask(second, "emulator_set_light", 2, level=1), BUSY, "still changing the TV")
        self.assertEqual(self.desk.names, ["One", "Two"])
        self.gate = 1
        self.assertEqual(sorted(number for number, _ in self.turn(first)), [1, 2])
        self.assertIn("result", self.ask(second, "emulator_set_light", 3, level=1))

    def test_limits(self):
        link = self.join()
        for number in range(assistant.MAX_CALLS):
            link.call(number, "emulator_wait", {"condition": "on"})
        self.refused(self.ask(link, number=9), BUSY, "4 commands are open.")
        others = [self.join() for _ in range(assistant.MAX_CLIENTS)]
        for other in others:
            other.call(1, "emulator_status", {})
        answers = self.turn(link, *others)
        self.assertEqual(sum("result" in message for _, message in answers), assistant.MAX_CLIENTS - 1)
        turned_away = next(message for _, message in answers if "error" in message)
        self.refused(turned_away, NOT_READY, "4 assistants are connected")

    def test_a_client_that_does_not_read_cannot_fill_the_memory(self):
        self.actions["emulator_capture"] = lambda desk: Answer({}, bytes(3 << 20), "image/png")
        link = self.join()
        for number in range(20):
            link.call(number, "emulator_capture", {})
        self.turn()
        client, = self.desk.clients
        self.assertLess(len(client.channel.outgoing), assistant.MAX_UNREAD + (5 << 20))
        answers = dict(self.turn(link, rounds=1000))
        self.assertEqual(len(answers), 20)
        self.assertIn("image", answers[assistant.MAX_CALLS])
        self.refused(answers[19], BUSY, "Read them first.")
        self.assertIn("result", self.ask(link, number=21))

    def test_input_is_checked_again_in_the_window(self):
        link = self.join()
        self.refused(self.ask(link, "emulator_wait", condition="never"), INVALID, "condition must be one of")
        self.refused(self.ask(link, "emulator_quit"), "unknown_tool", "Unknown tool")

    def test_cancel_and_client_loss_put_things_back(self):
        link, other = self.join(), self.join("Other")
        link.call(1, "emulator_power", {"action": "standby"})
        self.turn(link)
        link.cancel(1)
        self.assertEqual(self.turn(link), [])
        self.assertEqual((self.closed, self.desk.jobs), (1, []))
        link.call(2, "emulator_power", {"action": "standby"})
        self.turn(link)
        link.close()
        self.desk.poll()
        self.assertEqual((self.closed, self.desk.jobs, self.desk.names), (2, [], []))
        self.assertIn("result", self.ask(other, "emulator_set_light", level=1))

    def test_another_tv_session_is_noticed(self):
        link = self.join()
        link.call(1, "emulator_wait", {"condition": "on"})
        self.turn(link)
        self.session.window = screen()
        self.refused(dict(self.turn(link))[1], CHANGED, "opened another TV session while")
        self.refused(self.ask(link, "emulator_capture"), CHANGED, "Read emulator_status first.")
        self.assertEqual(self.ask(link)["result"]["session"], f"{os.getpid()}-2")
        self.assertIn("result", self.ask(link, "emulator_capture"))

    def test_a_mistake_in_one_command_stays_there(self):
        def broken(desk, **values):
            raise KeyError("a private detail")
        self.actions["emulator_capture"] = broken
        link = self.join()
        with contextlib.redirect_stderr(io.StringIO()) as printed:
            message = self.ask(link, "emulator_capture")
        self.refused(message, FAILED, "unexpected error")
        self.assertNotIn("private", message["error"]["message"])
        self.assertIn("private detail", printed.getvalue())
        self.assertIn("result", self.ask(link))

    def test_pictures_travel_beside_the_values(self):
        self.actions["emulator_capture"] = lambda desk, **values: Answer({"width": 1}, b"\x89PNG", "image/png")
        self.assertEqual(self.ask(self.join(), "emulator_capture"),
                         {"id": 1, "result": {"width": 1}, "image": "iVBORw==", "image_type": "image/png"})

    def test_progress_only_on_request_and_always_rising(self):
        clock = iter(range(1000))
        with patch.object(assistant.time, "monotonic", side_effect=lambda: next(clock)):
            quiet, link = self.join(), self.join()
            quiet.call(1, "emulator_wait", {"condition": "on"})
            link.call(1, "emulator_wait", {"condition": "on"}, progress=True)
            reports = [message["progress"] for _, message in self.turn(link)]
            self.assertEqual(quiet.receive(), [])
        self.assertGreater(len(reports), 2)
        self.assertEqual(reports, sorted(reports))
        self.assertEqual(len({done for done, _ in reports}), len(reports))

    def test_an_action_may_let_qt_run(self):
        """Saving a card shows progress in the window, so poll() starts again inside it."""
        link, other = self.join(), self.join("Other")
        seen = []

        def nested(desk, **values):
            other.call(5, "emulator_status", {})
            for step in range(50):
                self.desk.poll()
                seen.extend(other.receive())
                if step == 10:
                    link.cancel(1)
                desk.progress(step, 50)
            return {}
        self.actions["emulator_save"] = nested
        link.call(1, "emulator_save", {"what": "picture", "file": "a.png"})
        self.assertEqual(self.turn(link), [])
        self.assertEqual([number for number, _ in seen], [5])
        self.assertEqual(self.desk.jobs, [])


class Greeting(Room):
    def setUp(self):
        super().setUp()
        self.desk.allow("control")

    def raw(self, *messages):
        link = self.join()
        link._join()
        for message in messages:
            link.channel.send(message)
        self.desk.poll()
        return link.channel.receive(), link.channel

    def test_other_version_and_missing_hello(self):
        answers, channel = self.raw({"hello": "Old", "commands": "0" * 16}, {"call": 1, "name": "emulator_status"})
        self.assertIn("different versions", answers[0]["closing"])
        self.assertFalse(channel.open)
        answers, channel = self.raw({"call": 1, "name": "emulator_status"})
        self.assertEqual((answers, channel.open), ([], False))
        self.desk.poll()
        self.assertEqual(self.desk.clients, [])

    def test_names_stay_plain_text(self):
        for name, shown in (("  Claude Code ", "Claude Code"), ("<b>x</b>&y\n", "bx/by"), ("", "An assistant"),
                            ("x" * 99, "x" * 40), (["list"], "['list']")):
            with self.subTest(name):
                _, channel = self.raw({"hello": name, "commands": commands.digest()})
                self.assertEqual(self.desk.names, [shown])
                channel.close()
                self.desk.poll()

    def test_own_session_ends_with_its_client(self):
        self.desk.allow("off")
        near, far = socket.socketpair()
        self.desk.start_private(access.Channel(far, access.REQUEST_BYTES), "read")
        link = access.Link("Test", channel=access.Channel(near, access.ANSWER_BYTES))
        self.assertIn("result", self.ask(link))
        self.refused(self.ask(link, "emulator_press_keys", keys=["ok"]), FORBIDDEN, "reading only")
        self.assertEqual(list(self.folder.iterdir()), [])  # nobody else can join
        self.assertFalse(self.desk.ended)
        link.close()
        self.desk.poll()
        self.assertTrue(self.desk.ended)


if __name__ == "__main__":
    unittest.main()
