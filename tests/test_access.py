# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the private socket for assistants and the granted folder.

Covers sim/access.py with real Unix sockets in a temporary runtime folder:
who can reach a window and when, damaged or slow connections, the choice
between several windows, and names that would leave the folder for files.
"""

import os
from pathlib import Path
import socket
import stat
import tempfile
import unittest
from unittest.mock import patch

from sim import access, commands
from sim.commands import FAILED, INVALID, NOT_READY, CommandError


class Runtime(unittest.TestCase):
    """A private folder in place of the user's, so no real window is found or disturbed."""

    def setUp(self):
        self.home = Path(self.enterContext(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.")))
        self.enterContext(patch.dict(os.environ, XDG_RUNTIME_DIR=str(self.home)))
        self.folder = self.home / access.NAME

    def listen(self, pid=None):
        """A window's socket. Another PID stands for another window and has to be alive."""
        with patch("sim.access.os.getpid", return_value=pid or os.getpid()):
            listener = access.Listener()
        self.addCleanup(listener.close)
        return listener

    def accept(self, listener):
        channel = listener.accept()
        self.addCleanup(channel.close)
        return channel


class Window(Runtime):
    def test_private_socket_exists_only_while_listening(self):
        self.assertEqual(access.reachable(), {})
        listener = self.listen()
        self.assertEqual(listener.path, self.folder / f"{os.getpid()}.sock")
        self.assertEqual(stat.S_IMODE(self.folder.stat().st_mode), 0o700)
        self.assertEqual(stat.S_IMODE(listener.path.stat().st_mode), 0o600)
        self.assertIsNone(listener.accept())
        found = access.reachable()
        self.assertEqual(list(found), [str(os.getpid())])
        channel = listener.accept()
        self.assertTrue(channel.open)
        for end in (channel, *found.values()):
            end.close()
        listener.close()
        self.assertEqual(list(self.folder.iterdir()), [])
        self.assertEqual(access.reachable(), {})

    def test_unsafe_or_missing_runtime_folder(self):
        for value in ("", "relative/folder"):
            with self.subTest(value), patch.dict(os.environ, XDG_RUNTIME_DIR=value), self.assertRaises(OSError):
                access.Listener()
        self.folder.mkdir(mode=0o755)
        self.folder.chmod(0o755)
        with self.assertRaisesRegex(OSError, "only you can open"):
            access.Listener()
        self.folder.rmdir()
        elsewhere = self.home / "elsewhere"
        elsewhere.mkdir(mode=0o700)
        self.folder.symlink_to(elsewhere)
        with self.assertRaisesRegex(OSError, "only you can open"):
            access.Listener()
        self.assertEqual(list(elsewhere.iterdir()), [])
        self.assertEqual(access.reachable(), {})

    def test_removes_only_sockets_of_dead_windows(self):
        self.folder.mkdir(mode=0o700)
        gone = 2**22 + 1  # above the largest PID that Linux gives out
        for name in (f"{gone}.sock", f"{os.getppid()}.sock", "notes.sock", "notes.txt"):
            (self.folder / name).touch()
        self.listen()
        self.assertEqual({path.name for path in self.folder.iterdir()},
                         {f"{os.getpid()}.sock", f"{os.getppid()}.sock", "notes.sock", "notes.txt"})

    def test_a_window_that_hangs_does_not_hang_its_clients(self):
        self.listen()
        for _ in range(20):  # nobody accepts them, so the queue fills up
            if not (found := access.reachable()):
                break
            self.addCleanup(found.popitem()[1].close)
        self.assertEqual(access.reachable(), {})

    def test_another_user_is_turned_away(self):
        listener = self.listen()
        client = socket.socket(socket.AF_UNIX)
        self.addCleanup(client.close)
        client.connect(str(listener.path))
        with patch("sim.access.same_user", return_value=False):
            self.assertIsNone(listener.accept())
            self.assertEqual(access.reachable(), {})
        self.assertEqual(client.recv(1), b"")


class Lines(unittest.TestCase):
    def pair(self, longest=1000):
        near, far = socket.socketpair()
        channel = access.Channel(near, longest)
        self.addCleanup(channel.close)
        self.addCleanup(far.close)
        return channel, far

    def test_messages_in_pieces_and_together(self):
        channel, far = self.pair()
        self.assertEqual(channel.receive(), [])
        far.send(b'{"a": 1')
        self.assertEqual(channel.receive(), [])
        far.send(b'}\n{"b": 2}\n{"c"')
        self.assertEqual(channel.receive(), [{"a": 1}, {"b": 2}])
        far.send(b": 3}\n")
        self.assertEqual(channel.receive(), [{"c": 3}])
        far.send(b'{"last": 1}\n')
        far.close()
        self.assertEqual(channel.receive(), [{"last": 1}])
        self.assertFalse(channel.open)
        channel.send({"late": True})  # is dropped

    def test_damaged_or_endless_lines_close_the_channel(self):
        for data in (b"no json\n", b"[1]\n", b'"text"\n', b"\xff\n", b"[" * 900 + b"\n", b"x" * 1001):
            with self.subTest(data[:10]):
                channel, far = self.pair()
                far.send(data)
                self.assertEqual(channel.receive(), [])
                self.assertFalse(channel.open)

    def test_a_slow_reader_never_blocks_the_window(self):
        channel, far = self.pair()
        message = {"image": "x" * 3_000_000}
        channel.send(message)
        self.assertGreater(len(channel.outgoing), 0)
        reader = access.Channel(far, access.ANSWER_BYTES)
        got = []
        while not got:
            channel.flush()
            got = reader.receive()
        self.assertEqual(got, [message])
        self.assertFalse(channel.outgoing)
        reader.close()
        channel.send({"to": "nobody"})
        self.assertFalse(channel.outgoing)
        self.assertEqual(channel.receive(), [])
        self.assertFalse(channel.open)


class Client(Runtime):
    def refused(self, link, code, *texts):
        with self.assertRaises(CommandError) as caught:
            link.call(1, "emulator_status", {})
        self.assertEqual(caught.exception.code, code)
        for text in texts:
            self.assertIn(text, str(caught.exception))

    def test_finds_the_only_window_when_it_is_needed(self):
        link = access.Link("Test")
        self.addCleanup(link.close)
        self.refused(link, NOT_READY, "No open emulator window allows AI access.", "Read only or Read and control")
        window = self.listen()
        link.call(1, "emulator_status", {}, progress=True)
        channel = self.accept(window)
        hello, call = channel.receive()
        self.assertEqual(hello, {"hello": "Test", "commands": commands.digest(), "session": None})
        self.assertEqual(call, {"call": 1, "name": "emulator_status", "arguments": {}, "progress": True})
        channel.send({"welcome": "s1"})
        channel.send({"id": 1, "progress": [1, 2]})
        channel.send({"id": 1, "result": {"ok": True}, "session": "s1"})
        channel.send({"id": 7, "result": {"to": "nobody"}})
        self.assertEqual([number for number, _ in link.receive()], [1, 1])
        self.assertEqual((link.session, link.waiting), ("s1", set()))
        link.call(2, "emulator_wait", {"condition": "on"})
        link.cancel(2)
        link.cancel(2)
        self.assertEqual(channel.receive()[1:], [{"cancel": 2}])
        channel.send({"id": 2, "result": {"too": "late"}})
        self.assertEqual(link.receive(), [])

    def test_a_lost_window_fails_open_calls_and_a_new_one_is_joined(self):
        window = self.listen()
        link = access.Link("Test")
        self.addCleanup(link.close)
        link.call(1, "emulator_status", {})
        channel = self.accept(window)
        channel.send({"welcome": "s1"})
        channel.send({"closing": "The user turned AI access off."})
        channel.close()
        window.close()
        (number, message), = link.receive()
        self.assertEqual((number, message["error"]["code"]), (1, FAILED))
        self.assertIn("turned AI access off. This command may have had an effect", message["error"]["message"])
        self.refused(link, NOT_READY, "No open emulator window")
        window = self.listen()
        link.call(2, "emulator_status", {})
        hello, _ = self.accept(window).receive()
        self.assertEqual(hello["session"], "s1")  # lets the window notice that the caller expects another TV

    def test_a_window_that_never_welcomed_has_run_nothing(self):
        window = self.listen()
        link = access.Link("Test")
        link.call(1, "emulator_status", {})
        channel = window.accept()
        channel.send({"closing": "Different versions."})
        channel.close()
        self.assertEqual(link.receive(), [(1, {"error": {"code": NOT_READY, "message": "Different versions."}})])

    def test_never_guesses_between_windows(self):
        here, other = str(os.getpid()), str(os.getppid())
        windows = {here: self.listen(), other: self.listen(os.getppid())}
        self.refused(access.Link("Test"), NOT_READY, "2 emulator windows allow AI access", here, other, "--window")
        link = access.Link("Test", window=int(other))
        self.addCleanup(link.close)
        self.assertEqual(self.accept(windows[other]).receive(), [])  # the look at both windows above
        link.call(1, "emulator_status", {})
        self.assertEqual(len(self.accept(windows[other]).receive()), 2)
        windows[other].close()
        self.refused(access.Link("Test", window=int(other)), NOT_READY, f"Window {other} is closed")

    def test_a_private_session_is_never_replaced(self):
        self.listen()
        near, far = socket.socketpair()
        link = access.Link("Test", channel=access.Channel(near, access.ANSWER_BYTES))
        session = access.Channel(far, access.REQUEST_BYTES)
        link.call(1, "emulator_status", {})
        session.send({"closing": "Could not start the emulator."})
        session.close()
        for _ in range(2):  # The second time after the loss is known.
            link.receive()
            self.refused(link, NOT_READY, "Could not start the emulator.")

    def test_a_start_that_failed_before_the_first_call(self):
        self.listen()
        near, far = socket.socketpair()
        link = access.Link("Test", channel=access.Channel(near, access.ANSWER_BYTES))
        session = access.Channel(far, access.REQUEST_BYTES)
        session.send({"closing": "Could not start the emulator."})
        session.close()
        link.call(1, "emulator_status", {})  # nobody is there to take it
        [(number, message)] = link.receive()
        self.assertEqual((number, message["error"]["message"]), (1, "Could not start the emulator."))


class Files(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.")))
        self.granted = self.root / "saves"
        self.granted.mkdir()
        self.folder = access.SaveFolder(self.granted)

    def refused(self, name, code=INVALID, text="", endings=(".png",)):
        with self.subTest(name), self.assertRaises(CommandError) as caught:
            self.folder.new(name, endings)
        self.assertEqual(caught.exception.code, code)
        self.assertIn(text, str(caught.exception))

    def test_only_new_names_in_the_granted_folder(self):
        self.assertEqual(self.folder.new("a b.PNG", (".png",)), self.granted / "a b.PNG")
        for name in ("../a.png", "/tmp/a.png", "sub/a.png", "..", ".", ".hidden.png", "a\n.png", "a\0.png"):
            self.refused(name, text="plain name")
        for name in ("a.txt", "png", ""):
            self.refused(name, text="must end in .png")
        self.refused("a.img.zip", text="must end in .img or .img.gz", endings=(".img", ".img.gz"))
        (self.granted / "old.png").write_text("mine")
        (self.granted / "link.png").symlink_to(self.root / "nowhere")
        for name in ("old.png", "link.png"):
            self.refused(name, text="never replaced")

    def test_grant_needs_a_folder_and_ends_with_it(self):
        with self.assertRaises(OSError):
            access.SaveFolder(self.root / "missing")
        (self.root / "file").touch()
        with self.assertRaises(ValueError):
            access.SaveFolder(self.root / "file")
        self.granted.rename(self.root / "moved")
        self.refused("a.png", NOT_READY, "moved or replaced")
        self.granted.symlink_to(self.root / "moved")
        self.refused("a.png", NOT_READY, "moved or replaced")

    def test_write_is_private_and_never_replaces(self):
        path = self.granted / "a.png"
        access.write_new(path, b"picture")
        self.assertEqual((path.read_bytes(), stat.S_IMODE(path.stat().st_mode)), (b"picture", 0o600))
        with self.assertRaises(FileExistsError):
            access.write_new(path, b"other")
        (self.granted / "link.png").symlink_to(self.root / "nowhere")
        with self.assertRaises(FileExistsError):
            access.write_new(self.granted / "link.png", b"other")
        with self.assertRaises(TypeError):
            access.write_new(self.granted / "half.png", "not bytes")
        self.assertEqual(path.read_bytes(), b"picture")
        self.assertEqual({p.name for p in self.granted.iterdir()}, {"a.png", "link.png"})


if __name__ == "__main__":
    unittest.main()
